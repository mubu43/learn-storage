/* ==========================================================================
 *  emmc_sim.h - a tiny simulated eMMC/block storage source for the loader.
 *
 *  A real second-stage bootloader reads its payload (the kernel, or a next
 *  stage) from persistent storage -- typically an eMMC boot partition -- one
 *  512-byte block at a time. We model that here with an in-image block array so
 *  the "load a payload from block storage" flow is real, even though the media
 *  lives in RAM. Swapping this for a real SD/eMMC controller driver is the only
 *  change needed to boot from actual flash.
 * ========================================================================== */
#ifndef EMMC_SIM_H_
#define EMMC_SIM_H_

#include <stdint.h>
#include <stddef.h>

#define EMMC_BLOCK_SIZE  512

/* Read `count` blocks starting at logical block `lba` into `dst`.
 * Returns 0 on success, negative on out-of-range. */
int emmc_read_blocks(uint32_t lba, uint32_t count, void *dst);

/* Total number of blocks the simulated device holds. */
uint32_t emmc_block_count(void);

#endif /* EMMC_SIM_H_ */
