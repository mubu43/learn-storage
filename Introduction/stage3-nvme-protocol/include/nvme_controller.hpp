// =============================================================================
//  nvme_controller.hpp  -  An emulated NVMe controller
// -----------------------------------------------------------------------------
//  Stage 3 - Low-Level Protocols & Hardware Emulation
//
//  This class behaves like the *hardware*. It owns:
//
//    * A register file (the BAR / MMIO space) the driver pokes to configure it.
//    * Doorbell registers — when the driver writes a new SQ tail value, it is
//      "ringing the doorbell" to say "I queued a command, go process it".
//    * A backing store (the actual storage media behind the namespace).
//
//  A dedicated thread models the controller's autonomy: it spins watching the
//  doorbells, and when one rings it DMA-fetches commands out of host memory,
//  decodes them (Identify / Read / Write), transfers data via PRP pointers,
//  and posts completion entries back into the host's completion queue.
//
//  Everything the controller touches in "host RAM" goes through HostMemory,
//  reinforcing that the controller and driver only share *memory + addresses*.
// =============================================================================
#pragma once

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

#include "host_memory.hpp"
#include "nvme_spec.hpp"

namespace nvme {

class NvmeController {
public:
    // `host` is the shared simulated RAM. `capacity_blocks` sizes the device's
    // single namespace (each block is kLbaSize bytes).
    NvmeController(HostMemory& host, std::uint64_t capacity_blocks);
    ~NvmeController();

    NvmeController(const NvmeController&) = delete;
    NvmeController& operator=(const NvmeController&) = delete;

    // ---- The MMIO / BAR interface the driver uses --------------------------
    // Read or write a controller register by byte offset (see enum Register).
    std::uint64_t RegRead(std::uint32_t offset) const;
    void RegWrite(std::uint32_t offset, std::uint64_t value);

    // Ring a doorbell. `qid` is the queue id, `is_submission` selects the SQ
    // (new tail) vs CQ (new head) doorbell, and `value` is the new pointer.
    void RingDoorbell(std::uint32_t qid, bool is_submission, std::uint32_t value);

    // Block the caller until the controller reports ready (CSTS.RDY == 1).
    void WaitUntilReady() const;

    std::uint64_t capacity_blocks() const { return capacity_blocks_; }

private:
    // The controller's autonomous processing loop (runs on its own thread).
    void ControllerThread();

    // Process every pending command in the admin submission queue.
    void DrainAdminQueue();

    // Decode and execute a single command; returns the NVMe status code.
    std::uint16_t Execute(const SubmissionEntry& cmd, std::uint32_t& result);

    // Command handlers.
    std::uint16_t DoIdentify(const SubmissionEntry& cmd);
    std::uint16_t DoRead(const SubmissionEntry& cmd);
    std::uint16_t DoWrite(const SubmissionEntry& cmd);

    // Post a completion entry into the admin completion queue and flip phase.
    void PostCompletion(const SubmissionEntry& cmd, std::uint16_t status,
                        std::uint32_t result);

    HostMemory& host_;
    std::uint64_t capacity_blocks_;

    // The storage media behind namespace 1 (flat byte array).
    std::vector<std::uint8_t> media_;

    // ---- Register file -----------------------------------------------------
    std::atomic<std::uint64_t> cap_{0};
    std::atomic<std::uint32_t> cc_{0};
    std::atomic<std::uint32_t> csts_{0};
    std::atomic<std::uint32_t> aqa_{0};
    std::atomic<std::uint64_t> asq_{0};  // admin SQ base (host phys addr).
    std::atomic<std::uint64_t> acq_{0};  // admin CQ base (host phys addr).

    // ---- Doorbells + queue cursors -----------------------------------------
    std::atomic<std::uint32_t> sq_tail_{0};  // written by driver via doorbell.
    std::uint32_t sq_head_ = 0;              // advanced by controller.
    std::uint32_t cq_tail_ = 0;              // advanced by controller.
    std::atomic<std::uint32_t> cq_head_{0};  // written by driver via doorbell.
    std::uint8_t  cq_phase_ = 1;             // current phase tag bit.

    std::uint32_t sq_depth_ = 0;
    std::uint32_t cq_depth_ = 0;

    // ---- Controller thread management --------------------------------------
    std::atomic<bool> running_{false};
    std::thread thread_;
};

}  // namespace nvme
