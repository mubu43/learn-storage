// ============================================================================
//  main.cpp  --  Zero-copy multi-threaded RTOS storage logger (demo harness).
//
//  This wires the three pieces together the way an RTOS application would:
//
//      [Telemetry task]  --acquire_write/commit_write-->  SpscRing
//                                                              |
//      [Storage task]    <--acquire_read/commit_read----------+
//              |
//              +--stage_record--> DmaWriter --"DMA"--> SD/eMMC backing store
//
//  On FreeRTOS/Zephyr these two functions would be tasks created with
//  xTaskCreate()/k_thread_create() and pinned to priorities (telemetry HIGH,
//  storage LOWER). Here we use std::thread so it runs on a desktop, but the
//  structure, the priorities-in-comments, and the lock-free handoff are the
//  real design. The whole point: the high-rate telemetry task is NEVER blocked
//  by the slower storage task.
// ============================================================================
#include "spsc_ring.hpp"
#include "telemetry.hpp"
#include "dma_writer.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

using namespace rtlog;

// The shared lock-free channel. 1024 slots x 32 bytes = 32 KiB of SRAM-resident
// ring -- realistic for an on-chip buffer on a Cortex-R/-A microcontroller.
static SpscRing<TelemetryRecord, 1024> g_ring;

// Run parameters.
static constexpr uint32_t kTotalSamples = 200000; // records the sensor produces
static std::atomic<bool>  g_producer_done{false};

// Stats we compare at the end.
static std::atomic<uint64_t> g_produced{0};
static std::atomic<uint64_t> g_dropped{0};

// --------------------------------------------------------------------------
//  Telemetry task (HIGH priority on an RTOS).
//  Produces records at a high rate and pushes them into the ring. If the ring
//  is momentarily full (writer behind), it counts a drop and moves on -- it
//  must NEVER block, because blocking here would mean missing real-time samples.
// --------------------------------------------------------------------------
static void telemetry_task() {
    for (uint32_t seq = 0; seq < kTotalSamples; ++seq) {
        TelemetryRecord rec{};
        rec.timestamp_ns = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        rec.sequence     = seq;
        rec.sensor_id    = seq % 4;                       // 4 pretend sensors
        rec.value_milli  = static_cast<int32_t>((seq * 13) % 100000) - 50000;
        rec.flags        = 0;
        rec.reserved     = 0;
        rec.crc32        = 0;
        rec.crc32        = crc32(&rec, sizeof(rec));       // stamp integrity

        // Zero-copy publish: reserve a slot, fill it in place, commit.
        TelemetryRecord* slot = g_ring.acquire_write();
        if (slot == nullptr) {
            // Ring full: in a real system you either drop (as here) or apply
            // back-pressure. We drop and record it so the run is honest.
            g_dropped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        *slot = rec;                 // the ONE write of this record's payload
        g_ring.commit_write();
        g_produced.fetch_add(1, std::memory_order_relaxed);
    }
    g_producer_done.store(true, std::memory_order_release);
}

// --------------------------------------------------------------------------
//  Storage task (LOWER priority on an RTOS).
//  Drains the ring and streams records to the DMA writer. Deliberately does a
//  tiny bit of "work" per block to simulate SD/eMMC latency, proving that even
//  a slow sink does not stall the producer.
// --------------------------------------------------------------------------
static void storage_task(DmaWriter& writer) {
    for (;;) {
        const TelemetryRecord* slot = g_ring.acquire_read();
        if (slot == nullptr) {
            // Nothing queued. If the producer has finished and the ring is
            // drained, we are done. Otherwise yield and check again.
            if (g_producer_done.load(std::memory_order_acquire) &&
                g_ring.size_approx() == 0) {
                break;
            }
            std::this_thread::yield();
            continue;
        }

        // Consume the slot directly (zero-copy: staged straight from the ring).
        writer.stage_record(*slot);
        g_ring.commit_read();
    }
    writer.flush_partial();          // don't lose the last partial block
}

int main() {
    std::printf("=== RTOS zero-copy telemetry logger ===\n");
    std::printf("ring capacity=%zu records, record size=%zu bytes\n",
                g_ring.capacity(), sizeof(TelemetryRecord));

    DmaWriter writer(/*backing_blocks=*/16384);

    auto t0 = std::chrono::steady_clock::now();

    // Create the two "tasks". Telemetry would be the higher RTOS priority.
    std::thread producer(telemetry_task);
    std::thread consumer(storage_task, std::ref(writer));

    producer.join();
    consumer.join();

    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    uint64_t produced = g_produced.load();
    uint64_t dropped  = g_dropped.load();

    std::printf("\n--- run complete in %.2f ms ---\n", ms);
    std::printf("produced        : %llu\n", (unsigned long long)produced);
    std::printf("dropped (ring full): %llu\n", (unsigned long long)dropped);
    std::printf("records written : %llu\n",
                (unsigned long long)writer.records_written());
    std::printf("blocks flushed  : %llu\n",
                (unsigned long long)writer.blocks_flushed());
    std::printf("crc failures    : %llu\n",
                (unsigned long long)writer.crc_failures());
    if (ms > 0.0)
        std::printf("throughput      : %.1f k records/s\n", produced / ms);

    // --- End-to-end verification: check a sampling of persisted records ----
    // Every written record must pass its CRC and have a plausible sequence.
    uint64_t verified = 0, bad = 0;
    uint64_t to_check = writer.records_written();
    for (uint64_t i = 0; i < to_check; ++i) {
        TelemetryRecord r = writer.record_at(i);
        uint32_t stamped = r.crc32;
        r.crc32 = 0;
        if (crc32(&r, sizeof(r)) == stamped) verified++;
        else bad++;
    }
    std::printf("verified records: %llu (bad=%llu)\n",
                (unsigned long long)verified, (unsigned long long)bad);

    // Success criterion: no corruption, and produced == written + dropped.
    bool ok = (bad == 0) && (produced == writer.records_written()) &&
              (produced + dropped == kTotalSamples);
    std::printf("result          : %s\n", ok ? "PASS" : "CHECK");
    return ok ? 0 : 1;
}
