// =============================================================================
//  block_device.hpp
// -----------------------------------------------------------------------------
//  Stage 1 - User-Space Storage Simulation
//
//  A VirtualBlockDevice models the *physical* storage medium. Real storage
//  (HDD/SSD/eMMC/UFS) is addressed in fixed-size units called "blocks" or
//  "sectors". You can never read or write a single byte from a disk; the
//  smallest transfer unit is one block. This class enforces that rule on top
//  of either:
//
//    * a chunk of pre-allocated RAM (a "RAM disk"), or
//    * a raw binary file on the host filesystem (persistent backing store).
//
//  Educational goals:
//    * Understand block-level (not byte-level) addressing.
//    * See how a Logical Block Address (LBA) maps to a byte offset.
//    * Appreciate why all I/O is bounds-checked and block-aligned.
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace storage {

// A Logical Block Address: the "row number" of a block on the device.
using Lba = std::uint64_t;

// The classic sector size. Modern devices use 4096 ("4Kn" drives), but 512 is
// still emulated everywhere for backwards compatibility ("512e").
inline constexpr std::size_t kDefaultBlockSize = 512;

class VirtualBlockDevice {
public:
    // Create a RAM-backed device (volatile, fast, great for experiments).
    //   block_count  - number of addressable blocks.
    //   block_size   - bytes per block (512 or 4096 are typical).
    VirtualBlockDevice(std::uint64_t block_count,
                       std::size_t block_size = kDefaultBlockSize);

    // Create a FILE-backed device (data survives program restarts).
    // The file is created/truncated to block_count * block_size bytes.
    VirtualBlockDevice(const std::string& backing_file,
                       std::uint64_t block_count,
                       std::size_t block_size = kDefaultBlockSize);

    ~VirtualBlockDevice();

    // Non-copyable: a device owns a unique backing store.
    VirtualBlockDevice(const VirtualBlockDevice&) = delete;
    VirtualBlockDevice& operator=(const VirtualBlockDevice&) = delete;

    // Read exactly one block (block_size() bytes) at `lba` into `out`.
    // `out` must point to at least block_size() bytes. Throws on out-of-range.
    void ReadBlock(Lba lba, std::uint8_t* out);

    // Write exactly one block (block_size() bytes) from `data` at `lba`.
    // `data` must point to at least block_size() bytes. Throws on out-of-range.
    void WriteBlock(Lba lba, const std::uint8_t* data);

    std::size_t block_size() const { return block_size_; }
    std::uint64_t block_count() const { return block_count_; }
    std::uint64_t capacity_bytes() const { return block_count_ * block_size_; }
    bool is_file_backed() const { return file_backed_; }

private:
    // Translate an LBA into a flat byte offset and validate the access.
    std::uint64_t ByteOffset(Lba lba) const;

    std::size_t block_size_;
    std::uint64_t block_count_;
    bool file_backed_;

    // RAM backing store (used when file_backed_ == false).
    std::vector<std::uint8_t> ram_;

    // File backing store (used when file_backed_ == true).
    std::fstream file_;
};

}  // namespace storage
