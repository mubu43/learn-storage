// =============================================================================
//  main.cpp  -  Stage 1 demonstration / self-test harness
// -----------------------------------------------------------------------------
//  This program ties the three components together and prints what each layer
//  is doing so the concepts are observable:
//
//    VirtualBlockDevice  ->  raw block storage (RAM or file)
//    FlashTranslationLayer ->  wear leveling + out-of-place writes on top
//    IoScheduler         ->  async/sync request queues driven by worker threads
//
//  Run it and read the output top-to-bottom to follow the data path.
// =============================================================================
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

#include "block_device.hpp"
#include "ftl.hpp"
#include "io_queue.hpp"

namespace {

// Fill a buffer with a recognizable repeating pattern derived from `seed`.
std::vector<std::uint8_t> MakePattern(std::size_t size, std::uint8_t seed) {
    std::vector<std::uint8_t> buf(size);
    for (std::size_t i = 0; i < size; ++i) {
        buf[i] = static_cast<std::uint8_t>(seed + (i & 0xFF));
    }
    return buf;
}

void PrintStats(const storage::FlashTranslationLayer& ftl) {
    const storage::FtlStats s = ftl.stats();
    std::cout << "    FTL stats: writes=" << s.writes
              << " erases=" << s.erases
              << " gc_runs=" << s.garbage_collections
              << " wear[min=" << s.min_erase_count
              << ", max=" << s.max_erase_count << "]\n";
}

}  // namespace

int main() {
    using namespace storage;

    constexpr std::uint64_t kBlocks = 256;
    constexpr std::size_t kBlockSize = 4096;  // model a 4K-native device.

    std::cout << "=== Stage 1: User-Space Storage Simulation ===\n\n";

    // ---- Layer 1: the raw block device -------------------------------------
    VirtualBlockDevice device(kBlocks, kBlockSize);
    std::cout << "[1] VirtualBlockDevice: " << device.block_count()
              << " blocks x " << device.block_size() << " B = "
              << device.capacity_bytes() << " bytes (RAM-backed)\n\n";

    // ---- Layer 2: the FTL ---------------------------------------------------
    FlashTranslationLayer ftl(device, /*overprovision_pct=*/25);
    std::cout << "[2] FlashTranslationLayer exposes "
              << ftl.logical_capacity_blocks()
              << " logical blocks (rest reserved for wear leveling/GC)\n\n";

    // ---- Layer 3: the async I/O scheduler ----------------------------------
    IoScheduler io(ftl, /*worker_count=*/4);
    std::cout << "[3] IoScheduler started with worker threads\n\n";

    // ---- Demo A: synchronous round-trip ------------------------------------
    std::cout << "[A] Synchronous write+read of LBA 10...\n";
    const auto pattern = MakePattern(kBlockSize, 0xA5);
    IoResult w = io.Write(10, pattern);
    if (!w.ok) { std::cerr << "    write failed: " << w.error << "\n"; return 1; }
    IoResult r = io.Read(10);
    if (!r.ok) { std::cerr << "    read failed: " << r.error << "\n"; return 1; }
    std::cout << "    data integrity: "
              << (r.data == pattern ? "OK (read matches write)" : "MISMATCH")
              << "\n\n";

    // ---- Demo B: asynchronous fan-out --------------------------------------
    std::cout << "[B] Asynchronously submitting 32 writes at once...\n";
    std::vector<std::future<IoResult>> inflight;
    for (std::uint64_t lba = 0; lba < 32; ++lba) {
        inflight.push_back(
            io.SubmitWrite(lba, MakePattern(kBlockSize,
                                            static_cast<std::uint8_t>(lba))));
    }
    std::size_t ok_count = 0;
    for (auto& f : inflight) {
        if (f.get().ok) ++ok_count;
    }
    std::cout << "    completed " << ok_count << "/32 async writes\n\n";

    // ---- Demo C: hammer one LBA to exercise wear leveling -------------------
    std::cout << "[C] Rewriting LBA 5 one thousand times (wear-leveling test)\n";
    for (int i = 0; i < 1000; ++i) {
        IoResult res =
            io.Write(5, MakePattern(kBlockSize,
                                    static_cast<std::uint8_t>(i)));
        if (!res.ok) { std::cerr << "    write failed: " << res.error << "\n";
                       return 1; }
    }
    std::cout << "    1000 rewrites complete; note erases are spread out:\n";
    PrintStats(ftl);
    std::cout << "\n";

    // ---- Demo D: unwritten blocks read back as zeros -----------------------
    std::cout << "[D] Reading never-written LBA 200...\n";
    IoResult fresh = io.Read(200);
    bool all_zero = true;
    for (auto b : fresh.data) if (b != 0) { all_zero = false; break; }
    std::cout << "    " << (all_zero ? "OK (reads back as zeros)" : "NON-ZERO")
              << "\n\n";

    std::cout << "=== All demos finished successfully ===\n";
    return 0;
}
