/* ==========================================================================
 *  psci.h - PSCI (Power State Coordination Interface) for SMP bring-up.
 *
 *  PSCI is the ARM-standard firmware interface for CPU power control. A boot
 *  loader running at EL1 uses it to turn secondary cores ON without knowing the
 *  SoC-specific power-controller details -- it issues an SMC (Secure Monitor
 *  Call) that traps to the secure firmware (EL3 / on QEMU, the built-in PSCI
 *  emulation), which physically releases the target core.
 * ========================================================================== */
#ifndef PSCI_H_
#define PSCI_H_

#include <stdint.h>

/* PSCI function IDs (SMC32/SMC64 calling convention). We use the 64-bit
 * variants because we pass 64-bit entry-point addresses. */
#define PSCI_CPU_ON      0xC4000003UL   /* power a core on                 */
#define PSCI_CPU_OFF     0x84000002UL   /* power the calling core off      */
#define PSCI_SYSTEM_OFF  0x84000008UL   /* shut the whole system down      */

/* PSCI return codes. */
#define PSCI_SUCCESS           0
#define PSCI_NOT_SUPPORTED    (-1)
#define PSCI_INVALID_PARAMS   (-2)
#define PSCI_ALREADY_ON       (-4)

/*
 * Power on secondary core `target_cpu` (an MPIDR affinity value, e.g. 1,2,3)
 * and have it begin execution at `entry_point` with `context_id` passed in x0.
 * Returns a PSCI_* code.
 */
int64_t psci_cpu_on(uint64_t target_cpu, uint64_t entry_point, uint64_t context_id);

/* Power the whole machine off (used to end the demo cleanly under QEMU). */
void psci_system_off(void);

#endif /* PSCI_H_ */
