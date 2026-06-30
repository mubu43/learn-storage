// =============================================================================
//  ftl.cpp  -  implementation of the Flash Translation Layer.
//
//  To keep the model simple and readable we treat one VirtualBlockDevice block
//  as one flash "page", and we also treat one block as the unit of erase.
//  (Real flash erases many pages at once, but the algorithm is identical -- we
//  just choose granularity = 1 to keep the code clear.)
// =============================================================================
#include "ftl.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace storage {

FlashTranslationLayer::FlashTranslationLayer(VirtualBlockDevice& device,
                                             unsigned overprovision_pct)
    : device_(device), physical_blocks_(device.block_count()) {
    if (overprovision_pct >= 90) {
        throw std::invalid_argument("overprovision_pct must be < 90");
    }

    // Expose fewer logical blocks than physically exist. The hidden spare
    // capacity is what lets the FTL do out-of-place writes and wear leveling.
    logical_blocks_ =
        physical_blocks_ - (physical_blocks_ * overprovision_pct) / 100;
    if (logical_blocks_ == 0) {
        throw std::invalid_argument("device too small for overprovisioning");
    }

    l2p_.assign(logical_blocks_, kUnmapped);
    p2l_.assign(physical_blocks_, kUnmapped);
    phys_info_.assign(physical_blocks_, PhysicalBlockInfo{});
}

std::uint64_t FlashTranslationLayer::AllocateFreeBlock() {
    // WEAR LEVELING CORE: among all free physical blocks, choose the one that
    // has been erased the FEWEST times. This evens out wear so no single block
    // dies early.
    std::uint64_t best = kUnmapped;
    std::uint64_t best_erases = std::numeric_limits<std::uint64_t>::max();

    for (std::uint64_t p = 0; p < physical_blocks_; ++p) {
        if (phys_info_[p].free && phys_info_[p].erase_count < best_erases) {
            best = p;
            best_erases = phys_info_[p].erase_count;
        }
    }

    if (best == kUnmapped) {
        // No free blocks: try to reclaim stale ones, then retry once.
        GarbageCollect();
        for (std::uint64_t p = 0; p < physical_blocks_; ++p) {
            if (phys_info_[p].free && phys_info_[p].erase_count < best_erases) {
                best = p;
                best_erases = phys_info_[p].erase_count;
            }
        }
    }

    if (best == kUnmapped) {
        throw std::runtime_error("FTL out of space: no free physical blocks");
    }
    return best;
}

void FlashTranslationLayer::GarbageCollect() {
    // A physical block is "stale" if it is not free yet no logical block maps
    // to it (its data was superseded by an out-of-place write). Erasing it
    // returns it to the free pool. This mirrors SSD garbage collection.
    stats_.garbage_collections++;

    for (std::uint64_t p = 0; p < physical_blocks_; ++p) {
        if (phys_info_[p].free) continue;

        const std::uint64_t owner = p2l_[p];
        const bool still_valid =
            owner != kUnmapped && l2p_[owner] == p;

        if (!still_valid) {
            // Erase the block: increment its P/E (program/erase) counter and
            // return it to the free pool.
            phys_info_[p].erase_count++;
            phys_info_[p].free = true;
            p2l_[p] = kUnmapped;
            stats_.erases++;
        }
    }
}

void FlashTranslationLayer::Read(Lba logical, std::uint8_t* out) {
    if (logical >= logical_blocks_) {
        throw std::out_of_range("FTL read LBA out of range");
    }

    const std::uint64_t phys = l2p_[logical];
    if (phys == kUnmapped) {
        // Never-written logical blocks read back as zeros, just like a freshly
        // TRIM'd / unmapped region of a real SSD.
        std::fill(out, out + device_.block_size(), std::uint8_t{0});
        return;
    }
    device_.ReadBlock(phys, out);
}

void FlashTranslationLayer::Write(Lba logical, const std::uint8_t* data) {
    if (logical >= logical_blocks_) {
        throw std::out_of_range("FTL write LBA out of range");
    }

    // OUT-OF-PLACE UPDATE: never overwrite the existing physical page. Pick a
    // fresh, least-worn physical block, write there, then re-point the map.
    const std::uint64_t old_phys = l2p_[logical];
    const std::uint64_t new_phys = AllocateFreeBlock();

    device_.WriteBlock(new_phys, data);

    // Mark the new physical block as in use and update both maps.
    phys_info_[new_phys].free = false;
    p2l_[new_phys] = logical;
    l2p_[logical] = new_phys;

    // The previous physical block (if any) is now stale; leave it for the
    // garbage collector to erase later. This batching is exactly why SSDs can
    // be fast on writes but need background GC.
    (void)old_phys;

    stats_.writes++;
}

FtlStats FlashTranslationLayer::stats() const {
    FtlStats s = stats_;
    s.max_erase_count = 0;
    s.min_erase_count = std::numeric_limits<std::uint64_t>::max();
    for (const auto& info : phys_info_) {
        s.max_erase_count = std::max(s.max_erase_count, info.erase_count);
        s.min_erase_count = std::min(s.min_erase_count, info.erase_count);
    }
    if (phys_info_.empty()) s.min_erase_count = 0;
    return s;
}

}  // namespace storage
