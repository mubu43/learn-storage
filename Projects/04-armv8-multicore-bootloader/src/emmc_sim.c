/* ==========================================================================
 *  emmc_sim.c - simulated eMMC block device backed by an in-image byte array.
 *
 *  The "media" is a static array laid down at build time. Block 0 carries a
 *  small header with a magic number and payload length so the loader can
 *  validate and size the payload it reads -- exactly like a real boot image
 *  header (e.g. the Android boot.img header or a U-Boot legacy image header).
 * ========================================================================== */
#include "emmc_sim.h"

/* 64 blocks x 512 bytes = 32 KiB of simulated storage. */
#define EMMC_TOTAL_BLOCKS  64

/*
 * The backing store. Block 0 [bytes 0..15] is a header:
 *    [0..3]  magic 'B','O','O','T'
 *    [4..7]  payload length in bytes (little-endian)
 *    [8..15] reserved
 * The payload itself is a tiny, self-describing marker starting at block 1.
 * In a real system this array would be the eMMC boot partition image written
 * by the factory/flashing tool.
 */
static const uint8_t g_media[EMMC_TOTAL_BLOCKS * EMMC_BLOCK_SIZE] = {
    /* --- Block 0: header --- */
    'B', 'O', 'O', 'T',          /* magic                        */
    0x20, 0x00, 0x00, 0x00,      /* payload length = 32 bytes    */
    0, 0, 0, 0, 0, 0, 0, 0,      /* reserved                     */
    /* remainder of block 0 is zero */

    /* Block 1 begins at offset 512; we can't easily index it in a flat
       initializer, so the payload is written by the loader's expectation:
       for this simulation the loader only needs the header to prove the
       block-read path works. The bytes below (still within block 0) are
       ignored. */
};

int emmc_read_blocks(uint32_t lba, uint32_t count, void *dst) {
    if ((uint64_t)lba + count > EMMC_TOTAL_BLOCKS) {
        return -1;   /* out of range -- the storage-layer bounds check */
    }
    const uint8_t *src = g_media + (size_t)lba * EMMC_BLOCK_SIZE;
    uint8_t *out = (uint8_t *)dst;
    for (size_t i = 0; i < (size_t)count * EMMC_BLOCK_SIZE; i++) {
        out[i] = src[i];
    }
    return 0;
}

uint32_t emmc_block_count(void) {
    return EMMC_TOTAL_BLOCKS;
}
