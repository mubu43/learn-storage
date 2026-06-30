// =============================================================================
//  ftl.hpp  -  Flash Translation Layer simulation
// -----------------------------------------------------------------------------
//  Stage 1 - User-Space Storage Simulation
//
//  WHY AN FTL EXISTS
//  -----------------
//  NAND flash (the medium inside SSDs, eMMC and UFS) has two awkward physical
//  properties that a plain block device does NOT have:
//
//    1. ERASE-BEFORE-WRITE: A flash cell can be programmed (1 -> 0) quickly,
//       but to set bits back (0 -> 1) you must ERASE an entire "erase block"
//       (here we model a block = a group of pages). You cannot overwrite a
//       page in place; you must erase the whole block first.
//
//    2. LIMITED ENDURANCE: Each physical block survives only a finite number
//       of program/erase (P/E) cycles before it wears out. If the OS keeps
//       rewriting LBA 0, that one physical block would die quickly.
//
//  The Flash Translation Layer hides both problems from the upper layers. It
//  presents a clean array of overwritable Logical Block Addresses (LBAs) while
//  internally:
//
//    * MAPPING each logical address to a (possibly changing) physical address.
//    * Performing "out-of-place" updates: a write goes to a fresh physical
//      page and the old page is marked stale (to be erased/garbage-collected).
//    * WEAR LEVELING: spreading writes across physical blocks so they all age
//      evenly, by always choosing the least-worn free block.
//
//  This file implements a deliberately small, readable FTL so the mechanics
//  are easy to follow. It is NOT optimized; it is meant to be understood.
// =============================================================================
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "block_device.hpp"

namespace storage {

// Sentinel meaning "this logical page has never been written".
inline constexpr std::uint64_t kUnmapped = ~0ull;

// Per-physical-block bookkeeping used for wear leveling and reclamation.
struct PhysicalBlockInfo {
    std::uint64_t erase_count = 0;  // how many times this block was erased.
    bool free = true;               // true if available to receive a write.
};

// Statistics that make the FTL's behaviour observable in demos/tests.
struct FtlStats {
    std::uint64_t writes = 0;            // logical writes serviced.
    std::uint64_t erases = 0;            // physical erases performed.
    std::uint64_t garbage_collections = 0;
    std::uint64_t max_erase_count = 0;   // most-worn physical block.
    std::uint64_t min_erase_count = 0;   // least-worn physical block.
};

class FlashTranslationLayer {
public:
    // `device` is the underlying physical medium. `overprovision_pct` reserves
    // spare physical capacity (real SSDs do this) so the FTL always has empty
    // blocks to write into and to garbage-collect with.
    FlashTranslationLayer(VirtualBlockDevice& device,
                          unsigned overprovision_pct = 20);

    // Logical operations exposed to the upper layers. These look exactly like
    // a normal overwritable block device, hiding all flash quirks.
    void Read(Lba logical, std::uint8_t* out);
    void Write(Lba logical, const std::uint8_t* data);

    FtlStats stats() const;

    std::uint64_t logical_capacity_blocks() const { return logical_blocks_; }
    std::size_t block_size() const { return device_.block_size(); }

private:
    // Pick the free physical block with the lowest erase count (wear leveling).
    std::uint64_t AllocateFreeBlock();

    // Reclaim stale physical blocks when we run low on free ones.
    void GarbageCollect();

    VirtualBlockDevice& device_;

    std::uint64_t physical_blocks_;  // total physical blocks on the medium.
    std::uint64_t logical_blocks_;   // smaller: what we expose to the OS.

    // L2P map: logical block -> physical block (or kUnmapped).
    std::vector<std::uint64_t> l2p_;

    // Reverse map + state for every physical block.
    std::vector<std::uint64_t> p2l_;  // physical -> logical (or kUnmapped).
    std::vector<PhysicalBlockInfo> phys_info_;

    FtlStats stats_{};
};

}  // namespace storage
