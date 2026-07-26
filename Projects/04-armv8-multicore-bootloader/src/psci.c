/* ==========================================================================
 *  psci.c - PSCI calls implemented via the SMC instruction.
 *
 *  Each PSCI call is an SMC (Secure Monitor Call) following the ARM SMC Calling
 *  Convention: the function id goes in x0, arguments in x1..x3, and the result
 *  comes back in x0. The SMC traps to the secure firmware at EL3 (QEMU provides
 *  a built-in PSCI implementation), which performs the actual power operation.
 *
 *  This is the exact mechanism a real SMP kernel uses to bring up its
 *  application processors -- the bootloader here is doing, in miniature, what
 *  Linux's arch/arm64 PSCI cpu-on path does at scale.
 * ========================================================================== */
#include "psci.h"

/* Perform an SMC with up to four arguments and return x0. Written as inline
 * asm so the argument registers are pinned exactly where the SMC convention
 * requires them. */
static int64_t smc_call(uint64_t function_id, uint64_t arg0,
                        uint64_t arg1, uint64_t arg2) {
    register uint64_t x0 __asm__("x0") = function_id;
    register uint64_t x1 __asm__("x1") = arg0;
    register uint64_t x2 __asm__("x2") = arg1;
    register uint64_t x3 __asm__("x3") = arg2;

    __asm__ volatile(
        "smc #0"
        : "+r"(x0)                       /* x0 is both input and output */
        : "r"(x1), "r"(x2), "r"(x3)
        : "memory");

    return (int64_t)x0;
}

int64_t psci_cpu_on(uint64_t target_cpu, uint64_t entry_point,
                    uint64_t context_id) {
    /* CPU_ON(target_cpu_mpidr, entry_point_address, context_id) */
    return smc_call(PSCI_CPU_ON, target_cpu, entry_point, context_id);
}

void psci_system_off(void) {
    smc_call(PSCI_SYSTEM_OFF, 0, 0, 0);
    /* Should not return. */
    for (;;) {
        __asm__ volatile("wfe");
    }
}
