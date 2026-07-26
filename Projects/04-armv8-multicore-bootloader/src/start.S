/* ==========================================================================
 *  start.S - reset vector and early boot for a bare-metal ARMv8-A bootloader.
 *
 *  Target: QEMU 'virt' machine, Cortex-A53 x4, entered at EL3 (or EL2/EL1
 *  depending on QEMU flags; this code detects and steps down to EL1).
 *
 *  This is the very first code that runs after reset. There is no C runtime,
 *  no stack, no MMU, and (on secondary cores) not even a guarantee we are the
 *  boot CPU. Our job, in order:
 *
 *      1. Identify which CPU core we are (read MPIDR_EL1 affinity).
 *      2. Park every secondary core in a low-power WFE loop (they will be
 *         released later, one at a time, via PSCI CPU_ON).
 *      3. On the PRIMARY core only: drop from the current EL down to EL1,
 *         install a vector table, set up a stack, zero .bss, and jump to C.
 *
 *  Everything here is written to be position-aware and to make the CPU-state
 *  transitions explicit, because "which Exception Level am I in and what did I
 *  configure before dropping down" is the entire difficulty of ARMv8 boot.
 * ========================================================================== */

    .section .text.boot, "ax"
    .global _start

/* --- Register bit definitions we need for the EL transition ---------------- */
    .equ SCR_EL3_RW,      (1 << 10)   /* EL2/EL1 execute in AArch64          */
    .equ SCR_EL3_NS,      (1 << 0)    /* Non-secure below EL3                */
    .equ SCR_EL3_SMD,     (1 << 7)    /* (left clear so SMC still works)     */
    .equ SPSR_EL3_EL1H,   0x3c5       /* DAIF masked, return to EL1h         */
    .equ HCR_EL2_RW,      (1 << 31)   /* EL1 executes in AArch64             */
    .equ SPSR_EL2_EL1H,   0x3c5       /* DAIF masked, return to EL1h         */
    .equ SCTLR_EL1_RES1,  0x30d00800  /* reserved-1 bits for a sane SCTLR_EL1 */

_start:
    /* ----------------------------------------------------------------------
     * Step 1: who am I? MPIDR_EL1[7:0] is Aff0 = the CPU number on 'virt'.
     * ---------------------------------------------------------------------- */
    mrs     x0, mpidr_el1
    and     x0, x0, #0xFF           /* x0 = core id (0 == primary)          */
    cbz     x0, primary_core        /* core 0 boots; everyone else parks    */

/* --------------------------------------------------------------------------
 *  Secondary cores land here at reset. We do NOT want them running yet: the
 *  primary core must set up memory first. Park in WFE; PSCI CPU_ON will later
 *  wake a specific core and send it to _secondary_entry (see psci.c / payload).
 * -------------------------------------------------------------------------- */
secondary_park:
    wfe                             /* sleep until an event is signalled     */
    b       secondary_park          /* spurious wake -> sleep again          */

/* --------------------------------------------------------------------------
 *  PRIMARY CORE PATH
 * -------------------------------------------------------------------------- */
primary_core:
    /* ----------------------------------------------------------------------
     * Step 3a: figure out our current Exception Level and step down to EL1.
     * CurrentEL[3:2] holds the EL: 3=EL3, 2=EL2, 1=EL1.
     * ---------------------------------------------------------------------- */
    mrs     x0, CurrentEL
    lsr     x0, x0, #2
    cmp     x0, #3
    beq     from_el3
    cmp     x0, #2
    beq     from_el2
    b       at_el1                  /* already at EL1: nothing to drop        */

from_el3:
    /* Configure EL3 so that the level below runs in AArch64, non-secure.    */
    mov     x0, #(SCR_EL3_RW | SCR_EL3_NS)
    msr     scr_el3, x0
    /* Prepare a fake exception return that lands us in EL2 (EL1h if no EL2).*/
    ldr     x0, =SPSR_EL3_EL1H
    msr     spsr_el3, x0
    adr     x0, at_el1              /* return address after ERET             */
    msr     elr_el3, x0
    eret                            /* drop to EL1 (via the SPSR we set)      */

from_el2:
    /* Tell EL2 that EL1 will execute in AArch64.                            */
    mov     x0, #HCR_EL2_RW
    msr     hcr_el2, x0
    ldr     x0, =SPSR_EL2_EL1H
    msr     spsr_el2, x0
    adr     x0, at_el1
    msr     elr_el2, x0
    eret                            /* drop to EL1                            */

/* --------------------------------------------------------------------------
 *  Now executing at EL1. Set up the minimal C environment.
 * -------------------------------------------------------------------------- */
at_el1:
    /* Install the EL1 vector table so exceptions don't run off into space.  */
    adr     x0, vector_table
    msr     vbar_el1, x0

    /* Give SCTLR_EL1 sane reserved bits, MMU + caches OFF for now.          */
    ldr     x0, =SCTLR_EL1_RES1
    msr     sctlr_el1, x0
    isb

    /* Set up the primary stack. Stack grows down from __stack_top.          */
    ldr     x0, =__stack_top
    mov     sp, x0

    /* Zero the .bss section (C requires zero-initialized globals).          */
    ldr     x0, =__bss_start
    ldr     x1, =__bss_end
1:  cmp     x0, x1
    b.ge    2f
    str     xzr, [x0], #8
    b       1b
2:

    /* Jump to C. main() never returns; if it does, hang.                    */
    bl      main
hang:
    wfe
    b       hang

/* --------------------------------------------------------------------------
 *  _secondary_entry - where a core released by PSCI CPU_ON begins.
 *
 *  PSCI CPU_ON was given this address as the entry point plus a context id in
 *  x0. Each secondary sets up its own stack (offset by core id) and calls the
 *  C-level secondary_main().
 * -------------------------------------------------------------------------- */
    .global _secondary_entry
_secondary_entry:
    /* Vector table + SCTLR just like the primary.                          */
    adr     x1, vector_table
    msr     vbar_el1, x1
    ldr     x1, =SCTLR_EL1_RES1
    msr     sctlr_el1, x1
    isb

    /* Per-core stack: __sec_stack_top - (coreid * STACK_SIZE).             */
    mrs     x1, mpidr_el1
    and     x1, x1, #0xFF           /* core id                              */
    ldr     x2, =__sec_stack_top
    mov     x3, #4096               /* per-core secondary stack size        */
    mul     x4, x1, x3
    sub     x2, x2, x4
    mov     sp, x2

    /* x0 still holds the PSCI context id; pass it to C.                     */
    bl      secondary_main
3:  wfe
    b       3b

/* --------------------------------------------------------------------------
 *  Minimal EL1 vector table. 16 entries x 128 bytes, 2 KiB aligned.
 *  We only need it to exist and to trap safely; every entry hangs.
 * -------------------------------------------------------------------------- */
    .align 11
vector_table:
    .rept 16
    b       .            /* any exception: spin in place (visible in a debugger) */
    .align 7             /* each vector entry is 0x80 bytes                       */
    .endr
