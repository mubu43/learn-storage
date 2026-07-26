/* ==========================================================================
 *  boot.c - C entry point for the bare-metal ARMv8-A multicore bootloader.
 *
 *  By the time main() runs, start.S has already:
 *    - parked the secondary cores in WFE,
 *    - dropped the primary core to EL1,
 *    - installed a vector table, set up a stack, and zeroed .bss.
 *
 *  main() performs the recognizable "bootloader" work:
 *    1. Bring up the console (UART).
 *    2. Read and validate a payload header from simulated eMMC storage.
 *    3. Bring up the secondary CPU cores one at a time via PSCI CPU_ON,
 *       and wait for each to check in (a classic SMP boot barrier).
 *    4. Report success and power the machine off.
 *
 *  The interesting systems content is the SMP bring-up: the primary core and
 *  each freshly-woken secondary core synchronize through a shared, coherent
 *  memory flag -- the smallest possible model of how an OS onlines its CPUs.
 * ========================================================================== */
#include <stdint.h>
#include "uart.h"
#include "psci.h"
#include "emmc_sim.h"

/* Number of CPU cores we expect on the QEMU 'virt' machine (see Makefile -smp).*/
#define NUM_CORES  4

/* Entry symbol that PSCI-released secondary cores jump to (defined in start.S).*/
extern void _secondary_entry(void);

/*
 * Shared SMP state. `volatile` because these are written by one core and read
 * by another; the DMB/DSB barriers below provide the ordering. On real hardware
 * these live in normal cacheable memory once the MMU/caches are on; here (MMU
 * off) every access goes straight to DRAM, which is trivially coherent.
 */
static volatile uint32_t g_cores_online = 1;    /* primary counts itself   */
static volatile uint32_t g_release[NUM_CORES];  /* per-core "go" flags     */

/* Full data-memory barrier: make prior stores visible to other cores before
 * subsequent loads/stores. The bread-and-butter of lock-free SMP handoff. */
static inline void dmb(void) { __asm__ volatile("dmb sy" ::: "memory"); }

/*
 * secondary_main - the C code each secondary core runs after PSCI wakes it and
 * start.S sets up its per-core stack. It announces itself, atomically bumps the
 * online counter, and then waits for the primary to give it a task (here just a
 * release flag) before halting. This is the secondary side of the SMP barrier.
 */
void secondary_main(uint64_t context_id) {
    uint64_t core;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(core));
    core &= 0xFF;

    uart_puts("[core ");
    uart_puthex(core);
    uart_puts("] online (context=");
    uart_puthex(context_id);
    uart_puts(")\n");

    /* Publish that we are up. A real system would use LDXR/STXR for a true
     * atomic increment; with a single writer per core and a barrier this is
     * safe for the demo. */
    dmb();
    g_cores_online++;
    dmb();

    /* Wait for the primary to release us (models "wait for the scheduler"). */
    while (g_release[core] == 0) {
        __asm__ volatile("wfe");
    }

    uart_puts("[core ");
    uart_puthex(core);
    uart_puts("] released, halting.\n");

    /* Secondary work is done; spin low-power. */
    for (;;) {
        __asm__ volatile("wfe");
    }
}

/* Read and validate the payload header from simulated eMMC. Returns payload
 * length, or 0 on failure. */
static uint32_t load_payload(void) {
    uint8_t block0[EMMC_BLOCK_SIZE];

    uart_puts("[boot] reading payload header from eMMC block 0...\n");
    if (emmc_read_blocks(0, 1, block0) != 0) {
        uart_puts("[boot] ERROR: eMMC read failed\n");
        return 0;
    }

    /* Validate the 'BOOT' magic. */
    if (block0[0] != 'B' || block0[1] != 'O' ||
        block0[2] != 'O' || block0[3] != 'T') {
        uart_puts("[boot] ERROR: bad payload magic\n");
        return 0;
    }

    uint32_t len = (uint32_t)block0[4]        |
                   ((uint32_t)block0[5] << 8) |
                   ((uint32_t)block0[6] << 16)|
                   ((uint32_t)block0[7] << 24);

    uart_puts("[boot] payload header OK, length=");
    uart_puthex(len);
    uart_puts(" bytes\n");
    return len;
}

void main(void) {
    uart_init();
    uart_puts("\n=== ARMv8-A multicore bootloader ===\n");
    uart_puts("[boot] primary core at EL1, console up.\n");

    /* --- Stage 1: load a payload from block storage --------------------- */
    uint32_t payload_len = load_payload();
    if (payload_len == 0) {
        uart_puts("[boot] halting due to payload error.\n");
        psci_system_off();
    }

    /* --- Stage 2: bring up secondary cores one at a time via PSCI ------- */
    uart_puts("[boot] bringing up secondary cores via PSCI CPU_ON...\n");
    uint64_t entry = (uint64_t)&_secondary_entry;

    for (uint32_t cpu = 1; cpu < NUM_CORES; cpu++) {
        /* On the 'virt' machine the MPIDR affinity of core N is simply N. */
        int64_t rc = psci_cpu_on(cpu, entry, /*context_id=*/0xC0DE0000 + cpu);
        if (rc != PSCI_SUCCESS) {
            uart_puts("[boot] PSCI CPU_ON failed for core ");
            uart_puthex(cpu);
            uart_puts(" rc=");
            uart_puthex((uint64_t)rc);
            uart_puts("\n");
            continue;
        }

        /* SMP barrier: wait until this core has checked in before starting
         * the next one. Deterministic, easy-to-read bring-up ordering. */
        uint32_t want = cpu + 1;
        while (g_cores_online < want) {
            __asm__ volatile("wfe");
        }
    }

    uart_puts("[boot] all cores online: count=");
    uart_puthex(g_cores_online);
    uart_puts("\n");

    /* --- Stage 3: release the secondaries, then finish ------------------ */
    for (uint32_t cpu = 1; cpu < NUM_CORES; cpu++) {
        g_release[cpu] = 1;
    }
    dmb();
    __asm__ volatile("sev");   /* wake all cores waiting in WFE */

    uart_puts("[boot] handoff complete. System would now jump to the OS.\n");
    uart_puts("[boot] powering off.\n");
    psci_system_off();
}
