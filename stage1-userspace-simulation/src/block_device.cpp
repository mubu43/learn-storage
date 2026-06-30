// =============================================================================
//  block_device.cpp  -  implementation of the VirtualBlockDevice.
// =============================================================================
#include "block_device.hpp"

#include <cstring>
#include <stdexcept>

namespace storage {

VirtualBlockDevice::VirtualBlockDevice(std::uint64_t block_count,
                                       std::size_t block_size)
    : block_size_(block_size),
      block_count_(block_count),
      file_backed_(false),
      ram_(static_cast<std::size_t>(block_count * block_size), 0u) {
    if (block_size_ == 0 || block_count_ == 0) {
        throw std::invalid_argument("block_size and block_count must be > 0");
    }
}

VirtualBlockDevice::VirtualBlockDevice(const std::string& backing_file,
                                       std::uint64_t block_count,
                                       std::size_t block_size)
    : block_size_(block_size), block_count_(block_count), file_backed_(true) {
    if (block_size_ == 0 || block_count_ == 0) {
        throw std::invalid_argument("block_size and block_count must be > 0");
    }

    // Create (truncate) the file, then re-open for read+write binary access.
    {
        std::ofstream create(backing_file, std::ios::binary | std::ios::trunc);
        if (!create) {
            throw std::runtime_error("could not create backing file: " +
                                     backing_file);
        }
        // Grow the file to full capacity by seeking to the last byte and
        // writing a zero. This reserves the address space up front.
        create.seekp(static_cast<std::streamoff>(capacity_bytes() - 1));
        create.put('\0');
    }

    file_.open(backing_file,
               std::ios::binary | std::ios::in | std::ios::out);
    if (!file_) {
        throw std::runtime_error("could not open backing file: " +
                                 backing_file);
    }
}

VirtualBlockDevice::~VirtualBlockDevice() {
    if (file_backed_ && file_.is_open()) {
        file_.flush();
        file_.close();
    }
}

std::uint64_t VirtualBlockDevice::ByteOffset(Lba lba) const {
    // The single most important invariant of a block device: never let a
    // caller touch memory outside the device. This is the software analogue
    // of a disk returning an "LBA out of range" error.
    if (lba >= block_count_) {
        throw std::out_of_range("LBA " + std::to_string(lba) +
                                " exceeds device size " +
                                std::to_string(block_count_));
    }
    return lba * block_size_;
}

void VirtualBlockDevice::ReadBlock(Lba lba, std::uint8_t* out) {
    const std::uint64_t offset = ByteOffset(lba);

    if (file_backed_) {
        file_.seekg(static_cast<std::streamoff>(offset));
        file_.read(reinterpret_cast<char*>(out),
                   static_cast<std::streamsize>(block_size_));
        if (!file_) {
            throw std::runtime_error("file read failed at LBA " +
                                     std::to_string(lba));
        }
    } else {
        std::memcpy(out, ram_.data() + offset, block_size_);
    }
}

void VirtualBlockDevice::WriteBlock(Lba lba, const std::uint8_t* data) {
    const std::uint64_t offset = ByteOffset(lba);

    if (file_backed_) {
        file_.seekp(static_cast<std::streamoff>(offset));
        file_.write(reinterpret_cast<const char*>(data),
                    static_cast<std::streamsize>(block_size_));
        if (!file_) {
            throw std::runtime_error("file write failed at LBA " +
                                     std::to_string(lba));
        }
    } else {
        std::memcpy(ram_.data() + offset, data, block_size_);
    }
}

}  // namespace storage
