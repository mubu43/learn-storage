// ============================================================================
//  dma_writer.cpp  --  Implementation of the simulated DMA block-storage writer.
// ============================================================================
#include "dma_writer.hpp"

#include <cstring>
#include <stdexcept>

namespace rtlog {

DmaWriter::DmaWriter(std::size_t backing_blocks)
    : backing_(backing_blocks * kBlockSize, 0) {}

bool DmaWriter::stage_record(const TelemetryRecord& rec) {
    // Integrity guard: recompute the CRC over everything except the crc field
    // itself and compare. A corrupted record (e.g. torn write from the sensor)
    // is dropped rather than persisted, so the log never contains bad data.
    TelemetryRecord tmp = rec;
    uint32_t stamped = tmp.crc32;
    tmp.crc32 = 0;
    if (crc32(&tmp, sizeof(tmp)) != stamped) {
        crc_failures_++;
        return false;
    }

    // Append to the current staging block.
    staging_[staged_++] = rec;

    // Block full -> DMA it out.
    if (staged_ == kRecsPerBlock) {
        flush_block();
    }
    return true;
}

void DmaWriter::flush_block() {
    if (staged_ == 0) return;

    if (write_offset_ + kBlockSize > backing_.size()) {
        // Wrap around: treat the backing store as a circular log. A real system
        // might instead advance to the next erase block or stop.
        write_offset_ = 0;
    }

    // The "DMA" transfer: one contiguous copy of a full block. On hardware this
    // would be a descriptor handed to the SD/eMMC controller; the CPU would be
    // free during the transfer.
    std::memcpy(backing_.data() + write_offset_, staging_, kBlockSize);

    write_offset_    += kBlockSize;
    records_written_ += staged_;
    blocks_flushed_++;
    staged_ = 0;
}

void DmaWriter::flush_partial() {
    if (staged_ == 0) return;
    // Zero-pad the unused tail of the block so the DMA moves a full, defined
    // block (storage is block-granular; partial blocks are not a thing).
    std::memset(&staging_[staged_], 0,
                (kRecsPerBlock - staged_) * sizeof(TelemetryRecord));
    // records_written_ should count only real records, so flush_block adds
    // `staged_`; temporarily this counts the real ones since we padded after.
    flush_block();
}

const TelemetryRecord& DmaWriter::record_at(std::size_t index) const {
    std::size_t byte_off = index * sizeof(TelemetryRecord);
    if (byte_off + sizeof(TelemetryRecord) > backing_.size()) {
        throw std::out_of_range("DmaWriter::record_at out of range");
    }
    return *reinterpret_cast<const TelemetryRecord*>(backing_.data() + byte_off);
}

} // namespace rtlog
