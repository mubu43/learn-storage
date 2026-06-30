// ============================================================================
//  host_memory.hpp  --  Shared "DMA" memory arena between driver and device.
//
//  Real UFS controllers are bus-master DMA engines: the driver allocates buffers
//  in system RAM, hands the controller a *physical address*, and the controller
//  reads/writes that RAM directly without involving the CPU. To model that
//  faithfully (and to keep the controller and driver honestly decoupled) we put
//  every shared structure -- descriptors, UPIUs, data buffers -- into one flat
//  byte arena. The "physical address" of anything is just its offset into this
//  arena.
//
//  Why a flat arena instead of passing C++ objects around?
//    * It forces both sides to agree on a byte layout, exactly like hardware.
//    * It makes the data path zero-copy: the controller writes READ data
//      straight into the buffer the driver will later read from.
//    * It prevents "cheating" by calling methods across the boundary -- the
//      only currency is bytes at offsets.
// ============================================================================
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>
#include <stdexcept>

namespace ufs {

class HostMemory {
public:
    explicit HostMemory(std::size_t bytes) : arena_(bytes, 0) {}

    // Total size of the simulated physical memory.
    std::size_t size() const { return arena_.size(); }

    // Bump allocator: hand out a region and return its offset ("phys addr").
    // Alignment defaults to 8 bytes, matching typical descriptor alignment.
    uint32_t alloc(std::size_t bytes, std::size_t align = 8) {
        std::size_t base = (cursor_ + (align - 1)) & ~(align - 1);
        if (base + bytes > arena_.size()) {
            throw std::runtime_error("HostMemory: out of arena space");
        }
        cursor_ = base + bytes;
        return static_cast<uint32_t>(base);
    }

    // Typed view onto the arena at a given offset. Both driver and controller
    // use this to interpret bytes as descriptors / UPIUs. This is the moral
    // equivalent of casting a DMA pointer to a struct in a real driver.
    template <typename T>
    T* at(uint32_t offset) {
        if (offset + sizeof(T) > arena_.size()) {
            throw std::runtime_error("HostMemory: typed access out of bounds");
        }
        return reinterpret_cast<T*>(arena_.data() + offset);
    }

    // Raw byte pointer for data-segment copies (the zero-copy data path).
    uint8_t* bytes(uint32_t offset) {
        if (offset > arena_.size()) {
            throw std::runtime_error("HostMemory: byte access out of bounds");
        }
        return arena_.data() + offset;
    }

private:
    std::vector<uint8_t> arena_;
    std::size_t          cursor_ = 0;
};

} // namespace ufs
