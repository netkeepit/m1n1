/* SPDX-License-Identifier: MIT */

#include "psci.h"
#include "smp.h"
#include "types.h"
#include "utils.h"

struct psci_cpu {
    volatile u64 state;
    volatile u64 entry;
    volatile u64 context;
    u64 pad[PSCI_CPU_SIZE / 8 - 3];
};

_Static_assert(sizeof(struct psci_cpu) == PSCI_CPU_SIZE, "psci_cpu layout");

/*
 * Mailboxes, one cache line each, only ever accessed at EL3 with the MMU off.
 * They live in .data rather than .bss so that a parked CPU's state survives
 * m1n1 being re-entered from Linux (which clears .bss).
 */
struct psci_cpu psci_cpus[PSCI_MAX_CPUS]
    __attribute__((section(".data"), aligned(PSCI_CPU_SIZE)));

/* Written with the MMU off only (_reentry sets reentry_flag, the first member) */
struct {
    u64 reentry_flag;
    u64 boot_el3;
} psci_persist __attribute__((section(".data"), aligned(PSCI_CPU_SIZE)));

/* psci=1 from the payload, kept across a re-entry */
static u32 psci_mode __attribute__((section(".data")));

/* EL3 stacks a CPU gets when it leaves the pen */
static u8 psci_stacks[PSCI_MAX_CPUS][PSCI_STACK_SIZE] __attribute__((aligned(16)));

static bool psci_have_el3;
static bool reentered;

/* EL3 side */

static inline void psci_line_sync(volatile void *p)
{
    __asm__ volatile("dc civac, %0\n\tdsb sy" ::"r"(p) : "memory");
}

static int psci_mpidr_index(u64 mpidr)
{
    mpidr &= 0xff00ffffffUL;

    /* A7-A9: one cluster, Aff0 is the core */
    if (mpidr >= PSCI_MAX_CPUS)
        return -1;

    return mpidr;
}

static s64 psci_cpu_off(void)
{
    int idx = psci_mpidr_index(mrs(MPIDR_EL1));

    if (idx < 0)
        return PSCI_RET_DENIED;

    psci_pen(&psci_cpus[idx], (u64)&psci_stacks[idx][PSCI_STACK_SIZE]);
}

static s64 psci_cpu_on(u64 mpidr, u64 entry, u64 context)
{
    int idx = psci_mpidr_index(mpidr);

    if (idx < 0 || !entry)
        return PSCI_RET_INVALID_PARAMS;

    struct psci_cpu *c = &psci_cpus[idx];

    psci_line_sync(c);
    switch (c->state) {
        case PSCI_AFF_OFF:
            break;
        case PSCI_AFF_ON_PENDING:
            return PSCI_RET_ON_PENDING;
        default:
            /* Running, or never seen by us (still in m1n1 or never started) */
            return PSCI_RET_ALREADY_ON;
    }

    /* State before entry: the pen sets ON as soon as it sees the entry */
    c->context = context;
    c->state = PSCI_AFF_ON_PENDING;
    psci_line_sync(c);
    c->entry = entry;
    psci_line_sync(c);
    sysop("sev");

    return PSCI_RET_SUCCESS;
}

static s64 psci_affinity(u64 mpidr, u64 level)
{
    int idx = psci_mpidr_index(mpidr);

    if (idx < 0 || level)
        return PSCI_RET_INVALID_PARAMS;

    psci_line_sync(&psci_cpus[idx]);
    return psci_cpus[idx].state;
}

static s64 psci_features(u32 fid)
{
    switch (fid) {
        case PSCI_0_2_FN_PSCI_VERSION:
        case PSCI_0_2_FN_CPU_OFF:
        case PSCI_0_2_FN_CPU_ON:
        case PSCI_0_2_FN64_CPU_ON:
        case PSCI_0_2_FN_AFFINITY_INFO:
        case PSCI_0_2_FN64_AFFINITY_INFO:
        case PSCI_0_2_FN_MIGRATE_INFO_TYPE:
        case PSCI_1_0_FN_PSCI_FEATURES:
            return PSCI_RET_SUCCESS;
        default:
            /*
             * Includes SMCCC_VERSION (so callers assume SMCCC 1.0 and make
             * no other SMCs), CPU_SUSPEND, SYSTEM_OFF and SYSTEM_RESET.
             */
            return PSCI_RET_NOT_SUPPORTED;
    }
}

u64 psci_handle(u64 fid, u64 a1, u64 a2, u64 a3)
{
    u32 fn = fid;

    /* SMC32 calls carry 32-bit arguments */
    if (!(fn & 0x40000000)) {
        a1 = (u32)a1;
        a2 = (u32)a2;
        a3 = (u32)a3;
    }

    switch (fn) {
        case PSCI_0_2_FN_PSCI_VERSION:
            return 0x10000; /* 1.0 */
        case PSCI_0_2_FN_CPU_OFF:
            return psci_cpu_off();
        case PSCI_0_2_FN_CPU_ON:
        case PSCI_0_2_FN64_CPU_ON:
            return psci_cpu_on(a1, a2, a3);
        case PSCI_0_2_FN_AFFINITY_INFO:
        case PSCI_0_2_FN64_AFFINITY_INFO:
            return psci_affinity(a1, a2);
        case PSCI_0_2_FN_MIGRATE_INFO_TYPE:
            return 2; /* no trusted OS, nothing to migrate */
        case PSCI_1_0_FN_PSCI_FEATURES:
            return psci_features(a1);
        default:
            /* SYSTEM_RESET/SYSTEM_OFF too: the caller falls back to its own */
            return PSCI_RET_NOT_SUPPORTED;
    }
}

/* EL1 side */

void psci_note_boot_el(u64 el)
{
    /* MMU still off: these .data accesses are uncached, like the writers' */
    if (psci_persist.reentry_flag) {
        reentered = true;
        psci_persist.reentry_flag = 0;
    }
    if (el == 3)
        psci_persist.boot_el3 = 1;

    psci_have_el3 = psci_persist.boot_el3 && has_el3();
}

void psci_configure(const char *val)
{
    psci_mode = val[0] == '1';
    printf("PSCI: requested = %s\n", psci_mode ? "yes" : "no");
    printf("PSCI: resident EL3 detected = %s\n", psci_have_el3 ? "yes" : "no");
    printf("PSCI: active = %s\n", psci_active() ? "yes" : "no");
}

bool psci_active(void)
{
    return psci_mode && psci_have_el3;
}

bool psci_reentered(void)
{
    return reentered;
}

int psci_affinity_info(u64 mpidr)
{
    return psci_smc(PSCI_0_2_FN64_AFFINITY_INFO, mpidr, 0, 0);
}

static void psci_self_off(void)
{
    /* Only returns on failure; the core then stays in m1n1's loop */
    psci_smc(PSCI_0_2_FN_CPU_OFF, 0, 0, 0);
}

int psci_park_cpu(int cpu, u64 mpidr)
{
    if (psci_affinity_info(mpidr) == PSCI_AFF_OFF)
        return 0;

    smp_call0(cpu, psci_self_off);

    for (int i = 0; i < 100; i++) {
        if (psci_affinity_info(mpidr) == PSCI_AFF_OFF)
            return 0;
        udelay(1000);
    }

    return -1;
}

int psci_unpark_cpu(int index, u64 mpidr, void *stack_top)
{
    if (psci_affinity_info(mpidr) != PSCI_AFF_OFF)
        return -1;

    s64 ret = psci_smc(PSCI_0_2_FN64_CPU_ON, mpidr, (u64)psci_secondary_entry,
                       (u64)stack_top | (u64)index);

    return ret == PSCI_RET_SUCCESS ? 0 : -1;
}
