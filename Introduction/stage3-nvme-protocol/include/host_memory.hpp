// =============================================================================
//  host_memory.hpp  -  A simulated host physical address space for DMA
// -----------------------------------------------------------------------------
//  Stage 3 - Low-Level Protocols & Hardware Emulation
//
//  Real NVMe controllers do NOT receive data on a bus from the CPU. Instead the
//  driver places command structures and data buffers in host RAM and hands the
//  controller *physical addresses*. The controller then performs DMA — it reads
//  and writes host memory directly, with no CPU involvement.
//
//  To model that faithfully we give both "sides" (the driver and the emulated
//  controller) a shared flat byte array that stands in for physical RAM. An
//  address is just an index into this array. `Dma*` helpers are the controller's
//  view (it bus-masters the memory); `Cpu*` helpers are the driver's view.
//
//  This separation is the core teaching point of Stage 3: commands and data
//  travel through *shared memory + addresses*, not through function arguments.
// =============================================================================
#pragma once

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace nvme {

using PhysAddr = std::uint64_t;

class HostMemory {
public:
    explicit HostMemory(std::size_t bytes) : mem_(bytes, 0u) {}

    std::size_t size() const { return mem_.size(); }

    // Allocate `bytes` of (page-aligned) "physical" memory and return its
    // address. A trivial bump allocator — enough for a demo driver to lay out
    // its queues and buffers.
    PhysAddr Allocate(std::size_t bytes, std::size_t align = kPageSize) {
        PhysAddr aligned = (next_ + (align - 1)) & ~(static_cast<PhysAddr>(align) - 1);
        if (aligned + bytes > mem_.size()) {
            throw std::runtime_error("HostMemory: out of simulated RAM");
        }
        next_ = aligned + bytes;
        return aligned;
    }

    // ---- Controller-side DMA access (bus-mastering host memory) ------------
    void DmaRead(PhysAddr addr, void* dst, std::size_t len) const {
        Bounds(addr, len);
        std::memcpy(dst, mem_.data() + addr, len);
    }
    void DmaWrite(PhysAddr addr, const void* src, std::size_t len) {
        Bounds(addr, len);
        std::memcpy(mem_.data() + addr, src, len);
    }

    // ---- Driver-side (CPU) access ------------------------------------------
    void CpuWrite(PhysAddr addr, const void* src, std::size_t len) {
        Bounds(addr, len);
        std::memcpy(mem_.data() + addr, src, len);
    }
    void CpuRead(PhysAddr addr, void* dst, std::size_t len) const {
        Bounds(addr, len);
        std::memcpy(dst, mem_.data() + addr, len);
    }

    // Typed convenience wrappers used by both sides.
    template <typename T>
    void Store(PhysAddr addr, const T& value) {
        CpuWrite(addr, &value, sizeof(T));
    }
    template <typename T>
    T Load(PhysAddr addr) const {
        T value{};
        CpuRead(addr, &value, sizeof(T));
        return value;
    }

private:
    void Bounds(PhysAddr addr, std::size_t len) const {
        if (addr + len > mem_.size()) {
            throw std::out_of_range("HostMemory: DMA access out of bounds");
        }
    }

    std::vector<std::uint8_t> mem_;
    PhysAddr next_ = kPageSize;  // leave page 0 unused (a "null" guard page).
};

}  // namespace nvme
