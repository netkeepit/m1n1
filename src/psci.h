/* SPDX-License-Identifier: MIT */

#ifndef PSCI_H
#define PSCI_H

#ifndef __ASSEMBLER__
#include "types.h"
#endif

/*
 * Minimal PSCI 1.0 for SoCs where m1n1 owns EL3 (A7-A9 entered at EL3).
 * Only CPU_ON/CPU_OFF/AFFINITY_INFO and the discovery calls are implemented.
 * A CPU that calls CPU_OFF is not powered down: it waits at EL3, MMU and
 * caches off, until CPU_ON hands it a new EL1 entry point. That is what the
 * kernel needs to offline CPUs for kexec and CPU hotplug.
 */

#define PSCI_0_2_FN_PSCI_VERSION      0x84000000
#define PSCI_0_2_FN_CPU_SUSPEND       0x84000001
#define PSCI_0_2_FN_CPU_OFF           0x84000002
#define PSCI_0_2_FN_CPU_ON            0x84000003
#define PSCI_0_2_FN_AFFINITY_INFO     0x84000004
#define PSCI_0_2_FN_MIGRATE_INFO_TYPE 0x84000006
#define PSCI_0_2_FN_SYSTEM_OFF        0x84000008
#define PSCI_0_2_FN_SYSTEM_RESET      0x84000009
#define PSCI_1_0_FN_PSCI_FEATURES     0x8400000a
#define PSCI_0_2_FN64_CPU_ON          0xc4000003
#define PSCI_0_2_FN64_AFFINITY_INFO   0xc4000004

#define PSCI_RET_SUCCESS            0
#define PSCI_RET_NOT_SUPPORTED      -1
#define PSCI_RET_INVALID_PARAMS     -2
#define PSCI_RET_DENIED             -3
#define PSCI_RET_ALREADY_ON         -4
#define PSCI_RET_ON_PENDING         -5
#define PSCI_RET_INTERNAL_FAILURE   -6

#define PSCI_AFF_ON         0
#define PSCI_AFF_OFF        1
#define PSCI_AFF_ON_PENDING 2

#define PSCI_MAX_CPUS   4
#define PSCI_STACK_SIZE 0x4000

/* Layout shared with psci_asm.S */
#define PSCI_CPU_STATE   0x00
#define PSCI_CPU_ENTRY   0x08
#define PSCI_CPU_CONTEXT 0x10
#define PSCI_CPU_SIZE    0x80

#ifndef __ASSEMBLER__

/* Payload variable psci=1 */
void psci_configure(const char *val);
/* m1n1 entered at EL3 and psci=1 given: the kernel may use PSCI */
bool psci_active(void);
/* Called once from _start_c with the EL m1n1 was entered at */
void psci_note_boot_el(u64 el);
/* Set when m1n1 was re-entered from Linux (see psci_asm.S _reentry) */
bool psci_reentered(void);

/* EL1 side: SMC into our own EL3 */
s64 psci_smc(u64 fid, u64 a1, u64 a2, u64 a3);
int psci_affinity_info(u64 mpidr);
/* Park a secondary that is spinning in smp_secondary_entry() at EL3 */
int psci_park_cpu(int cpu, u64 mpidr);
/* Bring a parked CPU back into m1n1 (re-entry); returns 0 if it was parked */
int psci_unpark_cpu(int index, u64 mpidr, void *stack_top);

/* EL3 side */
u64 psci_handle(u64 fid, u64 a1, u64 a2, u64 a3);
void psci_pen(void *cpu, u64 stack_top) __attribute__((noreturn));
void psci_secondary_entry(void);
void _reentry(void);

#endif

#endif
