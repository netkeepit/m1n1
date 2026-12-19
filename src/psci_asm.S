/* SPDX-License-Identifier: MIT */

#include "psci.h"

#define DCSW_OP_DCCISW 0x1 // memory.h

.extern _v_sp0_sync
.extern _start
.extern _cpu_reset_c
.extern psci_handle
.extern psci_persist

.text

/*
 * Lower-EL synchronous exceptions. At EL3, an SMCCC call (smc #0 from EL1)
 * goes to the PSCI dispatcher; everything else, and every exception taken
 * at EL1/EL2, takes the usual path.
 */
.globl _v_lower_sync
.type _v_lower_sync, @function
_v_lower_sync:
    stp x16, x17, [sp, #-16]!
    mrs x16, CurrentEL
    cmp x16, #0xc
    b.ne 1f
    mrs x16, esr_el3
    lsr x17, x16, #26
    cmp x17, #0x17 // EC: SMC from AArch64
    b.ne 1f
    tst x16, #0xffff // imm16 == 0: SMCCC
    b.ne 1f
    ldp x16, x17, [sp], #16
    b psci_smc_entry
1:
    ldp x16, x17, [sp], #16
    b _v_sp0_sync

/*
 * SMCCC 1.0: x0-x17 may be clobbered, x18-x30 and SP_EL1 belong to the
 * caller. x0-x3 go straight to psci_handle(). ELR/SPSR are saved in case
 * anything below takes an exception at EL3.
 */
.type psci_smc_entry, @function
psci_smc_entry:
    stp x29, x30, [sp, #-16]!
    mrs x29, elr_el3
    mrs x30, spsr_el3
    stp x29, x30, [sp, #-16]!
    str x18, [sp, #-16]!
    bl psci_handle
    ldr x18, [sp], #16
    ldp x29, x30, [sp], #16
    msr elr_el3, x29
    msr spsr_el3, x30
    ldp x29, x30, [sp], #16
    eret

/*
 * psci_pen(struct psci_cpu *me, u64 stack_top): CPU_OFF. Never returns.
 *
 * The core is not powered down. It writes its L1D back, marks itself OFF and
 * waits in WFE at EL3 (MMU off, so every access here is non-cacheable) for
 * CPU_ON to post an entry point. It then enters EL1 there with the MMU off,
 * a clean I-cache and TLB, and x0 = context id, like a core coming out of
 * reset. SP_EL3 is reset to this core's own static stack.
 */
.globl psci_pen
.type psci_pen, @function
psci_pen:
    mov x19, x0
    mov x20, x1

    // A pending timer interrupt must not keep waking WFE.
    msr cntp_ctl_el0, xzr
    msr cntv_ctl_el0, xzr
    isb

    // Clean and invalidate this core's L1D (L2 is shared and coherent).
    mov x0, #DCSW_OP_DCCISW
    bl dcsw_op_level1
    dsb sy

    str xzr, [x19, #PSCI_CPU_ENTRY]
    mov x1, #PSCI_AFF_OFF
    str x1, [x19, #PSCI_CPU_STATE]
    dc civac, x19
    dsb sy
    sev

1:
    wfe
    dc civac, x19
    dsb sy
    ldr x2, [x19, #PSCI_CPU_ENTRY]
    cbz x2, 1b

    ldr x0, [x19, #PSCI_CPU_CONTEXT]
    str xzr, [x19, #PSCI_CPU_ENTRY]
    mov x1, #PSCI_AFF_ON
    str x1, [x19, #PSCI_CPU_STATE]
    dc civac, x19
    dsb sy

    // Nothing of the previous kernel's EL1 context may survive.
    ic iallu
    tlbi alle1
    dsb sy
    mov x1, #0x0800 // SCTLR_EL1: RES1 bits only, MMU and caches off
    movk x1, #0x30d0, lsl #16
    msr sctlr_el1, x1
    mov x1, #0x3c5 // EL1h, DAIF masked
    msr spsr_el3, x1
    msr elr_el3, x2
    mov sp, x20
    isb
    eret

/* EL1 side: s64 psci_smc(u64 fid, u64 a1, u64 a2, u64 a3) */
.globl psci_smc
.type psci_smc, @function
psci_smc:
    smc #0
    ret

/*
 * CPU_ON target when m1n1 takes a parked core back after a re-entry.
 * x0 = EL1 stack top | m1n1 CPU index (stack tops are 16 KiB aligned).
 */
.globl psci_secondary_entry
.type psci_secondary_entry, @function
psci_secondary_entry:
    and x1, x0, #0xf
    bic x0, x0, #0xf
    msr tpidr_el1, x1
    mov sp, x0
    bl _cpu_reset_c
    b .

/*
 * Re-entry from Linux (a kexec'd trampoline, see docs/boot/warm-reboot.md):
 * EL1, MMU and caches off, x0 = a copy of the original boot_args.
 * Linux may hold clean lines of this image in its linear map, so drop them
 * before m1n1 writes its .bss uncached and then reads it with caches on.
 */
.globl _reentry
.type _reentry, @function
_reentry:
    mov x19, x0
    adrp x1, _base
    adrp x2, _end
1:
    dc civac, x1
    add x1, x1, #64
    cmp x1, x2
    b.lo 1b
    dsb sy
    ic iallu
    dsb sy
    isb

    adrp x1, psci_persist // .reentry_flag
    add x1, x1, :lo12:psci_persist
    mov x2, #1
    str x2, [x1]
    dc civac, x1
    dsb sy

    mov x0, x19
    b _start
