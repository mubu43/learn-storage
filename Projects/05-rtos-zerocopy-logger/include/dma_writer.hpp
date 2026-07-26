// ============================================================================
//  dma_writer.hpp  --  Simulated block-storage writer with DMA-style batching.
//
//  This models the "storage writer thread" that streams telemetry to an SD/eMMC
//  card. Real eMMC/SD is written in blocks (512 bytes), and the efficient way to
//  do it is DMA: hand the controller a pointer + length and let it move the
//  bytes while the CPU does other work.
//
//  We model that with:
//    * a block-sized staging buffer the writer fills from ring slots,
//    * a "DMA" flush that copies a full block to the backing store in one shot,
//    * a byte/record counter so main() can verify nothing was lost or corrupted.
//
//  The key real-time property demonstrated here: the writer NEVER blocks the
//  producer. It only ever reads from its own end of the lock-free ring, so a
//  slow flush (a real SD card can stall for milliseconds) cannot stall
//  telemetry capture -- capture just fills the ring, and the writer drains it
//  when the card is ready.
// ============================================================================
#pragma once

#include "telemetry.hpp"

#include <cstdint>
#include <vector>
#include <cstddef>

namespace rtlog {

class DmaWriter {
public:
    static constexpr std::size_t kBlockSize    = 512; // SD/eMMC block size
    static constexpr std::size_t kRecsPerBlock = kBlockSize / sizeof(TelemetryRecord);

    explicit DmaWriter(std::size_t backing_blocks = 4096);

    // Stage one record into the current block. When the block fills, it is
    // flushed via flush_block(). Returns false if the record fails its CRC
    // check (integrity guard) -- such a record is dropped, not persisted.
    bool stage_record(const TelemetryRecord& rec);

    // Force any partially-filled block out to storage (called at shutdown so
    // the tail of the stream is not lost).
    void flush_partial();

    // ---- Verification / stats (read after the run) -----------------------
    uint64_t records_written() const { return records_written_; }
    uint64_t blocks_flushed()  const { return blocks_flushed_; }
    uint64_t crc_failures()    const { return crc_failures_; }

    // Read back a persisted record for end-to-end verification.
    const TelemetryRecord& record_at(std::size_t index) const;

private:
    // The "DMA" transfer: move one full staging block into the backing store.
    void flush_block();

    std::vector<uint8_t>  backing_;        // simulated SD/eMMC media
    std::size_t           write_offset_ = 0;

    // Current block being assembled.
    TelemetryRecord staging_[kRecsPerBlock];
    std::size_t     staged_ = 0;

    uint64_t records_written_ = 0;
    uint64_t blocks_flushed_  = 0;
    uint64_t crc_failures_    = 0;
};

} // namespace rtlog
