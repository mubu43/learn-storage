// ============================================================================
//  telemetry.hpp  --  The fixed-size telemetry record moved through the ring.
//
//  Records are POD (plain-old-data) and a fixed size on purpose:
//    * Fixed size -> the SPSC ring is a flat array with no per-element
//      allocation, so acquire_write() is O(1) and allocation-free (mandatory on
//      a real-time path -- malloc is not real-time).
//    * POD -> a record can be handed to a DMA engine as raw bytes with no
//      serialization step (the zero-copy goal).
//
//  On a real Cortex-R/-A system these fields would be filled from ADC reads,
//  IMU samples, or a timestamped sensor bus. Here we synthesize them, but the
//  layout and the data path are exactly what real telemetry logging uses.
// ============================================================================
#pragma once

#include <cstdint>

namespace rtlog {

// One sensor sample. 32 bytes keeps many records per storage block (512 bytes
// / 32 = 16 records per block), which is convenient for block-aligned writes.
struct TelemetryRecord {
    uint64_t timestamp_ns;   // capture time (monotonic)
    uint32_t sequence;       // producer sequence number (gap detection)
    uint32_t sensor_id;      // which sensor produced this
    int32_t  value_milli;    // sample value in milli-units (fixed point)
    uint32_t flags;          // status/quality bits
    uint32_t crc32;          // integrity check over the record
    uint32_t reserved;       // pad to 32 bytes / future use
};

static_assert(sizeof(TelemetryRecord) == 32,
              "TelemetryRecord must stay 32 bytes for block-aligned DMA");

// Simple CRC-32 (IEEE) over a byte range. Used by the producer to stamp each
// record and by the writer to verify integrity end-to-end -- the storage-layer
// guarantee that what was sampled is what gets persisted.
inline uint32_t crc32(const void* data, std::size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

} // namespace rtlog
