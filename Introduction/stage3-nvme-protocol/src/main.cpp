// =============================================================================
//  main.cpp  -  Stage 3 driver: a host-side NVMe "mini driver"
// -----------------------------------------------------------------------------
//  This program plays the role of the OS NVMe driver talking to the emulated
//  controller. It demonstrates the *real* NVMe initialization and command
//  submission sequence, but against simulated MMIO + DMA:
//
//    1. Read CAP, lay out the Admin Submission/Completion Queues in host RAM.
//    2. Program AQA / ASQ / ACQ registers, then set CC.EN to enable the
//       controller and spin on CSTS.RDY.
//    3. Build 64-byte command entries in host memory, ring the submission
//       doorbell, and poll the completion queue using the phase tag.
//
//  Commands exercised: Identify (read the model string), Write, Read.
// =============================================================================
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "host_memory.hpp"
#include "nvme_controller.hpp"
#include "nvme_spec.hpp"

using namespace nvme;

namespace {

constexpr std::uint32_t kAdminQueueDepth = 32;

// A tiny driver-side helper that owns the admin queue cursors and knows how to
// submit a command + wait for its completion via the phase tag.
struct DriverContext {
    HostMemory& host;
    NvmeController& ctrl;

    PhysAddr asq = 0;   // admin submission queue base.
    PhysAddr acq = 0;   // admin completion queue base.
    std::uint32_t sq_tail = 0;
    std::uint32_t cq_head = 0;
    std::uint8_t  cq_phase = 1;  // expected phase tag for the next completion.

    // Submit `cmd`, ring the doorbell, then poll the CQ until our completion
    // appears (detected by the phase tag flipping to the expected value).
    CompletionEntry SubmitAndWait(SubmissionEntry cmd) {
        // 1) Place the command in the submission queue slot at the tail.
        const PhysAddr slot = asq + static_cast<PhysAddr>(sq_tail) * kSqEntrySize;
        host.CpuWrite(slot, &cmd, sizeof(cmd));

        // 2) Advance our tail and ring the submission doorbell.
        sq_tail = (sq_tail + 1) % kAdminQueueDepth;
        ctrl.RingDoorbell(/*qid=*/0, /*is_submission=*/true, sq_tail);

        // 3) Poll the completion queue entry at our head until its phase tag
        //    matches what we expect -> the controller has posted it.
        CompletionEntry cqe{};
        const PhysAddr cqe_addr =
            acq + static_cast<PhysAddr>(cq_head) * kCqEntrySize;
        for (;;) {
            host.CpuRead(cqe_addr, &cqe, sizeof(cqe));
            if ((cqe.status & 0x1) == cq_phase) break;
        }

        // 4) Advance our completion head, flip expected phase on wrap, and ring
        //    the completion doorbell so the controller knows we consumed it.
        cq_head = (cq_head + 1) % kAdminQueueDepth;
        if (cq_head == 0) cq_phase ^= 1;
        ctrl.RingDoorbell(/*qid=*/0, /*is_submission=*/false, cq_head);
        return cqe;
    }
};

const char* StatusName(std::uint16_t status_code) {
    switch (status_code) {
        case kStatusSuccess:        return "SUCCESS";
        case kStatusInvalidOpcode:  return "INVALID_OPCODE";
        case kStatusInvalidField:   return "INVALID_FIELD";
        case kStatusLbaOutOfRange:  return "LBA_OUT_OF_RANGE";
        default:                    return "ERROR";
    }
}

}  // namespace

int main() {
    std::cout << "=== Stage 3: Emulated NVMe Controller ===\n\n";

    // Simulated host physical RAM shared between "driver" and "controller".
    HostMemory host(/*bytes=*/8 * 1024 * 1024);

    // The emulated controller backs a 4096-block (2 MiB) namespace.
    NvmeController ctrl(host, /*capacity_blocks=*/4096);

    DriverContext drv{host, ctrl};

    // ---- Phase 1: controller initialization --------------------------------
    std::cout << "[init] CAP register = 0x" << std::hex << ctrl.RegRead(kRegCAP)
              << std::dec << " (MQES+1 = "
              << ((ctrl.RegRead(kRegCAP) & 0xFFFF) + 1) << " entries)\n";

    // Allocate the admin queues in host memory (page-aligned).
    drv.asq = host.Allocate(kAdminQueueDepth * kSqEntrySize);
    drv.acq = host.Allocate(kAdminQueueDepth * kCqEntrySize);
    std::cout << "[init] Admin SQ @ 0x" << std::hex << drv.asq
              << ", Admin CQ @ 0x" << drv.acq << std::dec << "\n";

    // Program the controller registers exactly like a real driver:
    //   AQA encodes (depth-1) for both admin queues.
    const std::uint32_t aqa =
        ((kAdminQueueDepth - 1) << 16) | (kAdminQueueDepth - 1);
    ctrl.RegWrite(kRegAQA, aqa);
    ctrl.RegWrite(kRegASQ, drv.asq);
    ctrl.RegWrite(kRegACQ, drv.acq);

    // Enable the controller and wait for it to report ready.
    ctrl.RegWrite(kRegCC, kCC_EN);
    ctrl.WaitUntilReady();
    std::cout << "[init] CSTS.RDY observed -> controller is ready\n\n";

    // ---- Phase 2: Identify Controller --------------------------------------
    std::cout << "[A] Identify Controller (opcode 0x06, CNS=1)\n";
    const PhysAddr id_buf = host.Allocate(4096);
    {
        SubmissionEntry cmd{};
        cmd.opcode = kAdminIdentify;
        cmd.command_id = 1;
        cmd.nsid = 0;
        cmd.prp1 = id_buf;
        cmd.cdw10 = 0x01;  // CNS = Identify Controller.

        CompletionEntry cqe = drv.SubmitAndWait(cmd);
        std::cout << "    status = " << StatusName(cqe.status >> 1) << "\n";

        IdentifyController id{};
        host.CpuRead(id_buf, &id, sizeof(id));
        std::string model(id.model.data(), id.model.size());
        std::cout << "    model  = \"" << model << "\"\n\n";
    }

    // ---- Phase 3: Write then Read, proving DMA round-trips -----------------
    const PhysAddr data_buf = host.Allocate(4096);
    const std::uint64_t target_lba = 100;

    std::cout << "[B] Write 1 block to LBA " << target_lba << " (opcode 0x01)\n";
    {
        // Fill the host data buffer with a recognizable payload.
        std::vector<std::uint8_t> payload(kLbaSize);
        for (std::size_t i = 0; i < payload.size(); ++i)
            payload[i] = static_cast<std::uint8_t>('A' + (i % 26));
        host.CpuWrite(data_buf, payload.data(), payload.size());

        SubmissionEntry cmd{};
        cmd.opcode = kNvmWrite;
        cmd.command_id = 2;
        cmd.nsid = 1;
        cmd.prp1 = data_buf;
        cmd.cdw10 = static_cast<std::uint32_t>(target_lba & 0xFFFFFFFF);
        cmd.cdw11 = static_cast<std::uint32_t>(target_lba >> 32);
        cmd.cdw12 = 0;  // NLB is zero-based: 0 means 1 block.

        CompletionEntry cqe = drv.SubmitAndWait(cmd);
        std::cout << "    status = " << StatusName(cqe.status >> 1) << "\n\n";
    }

    std::cout << "[C] Read it back into a different buffer (opcode 0x02)\n";
    const PhysAddr read_buf = host.Allocate(4096);
    {
        SubmissionEntry cmd{};
        cmd.opcode = kNvmRead;
        cmd.command_id = 3;
        cmd.nsid = 1;
        cmd.prp1 = read_buf;
        cmd.cdw10 = static_cast<std::uint32_t>(target_lba & 0xFFFFFFFF);
        cmd.cdw11 = static_cast<std::uint32_t>(target_lba >> 32);
        cmd.cdw12 = 0;

        CompletionEntry cqe = drv.SubmitAndWait(cmd);
        std::cout << "    status = " << StatusName(cqe.status >> 1) << "\n";

        std::vector<std::uint8_t> got(kLbaSize), expected(kLbaSize);
        host.CpuRead(read_buf, got.data(), got.size());
        host.CpuRead(data_buf, expected.data(), expected.size());
        std::cout << "    DMA round-trip integrity: "
                  << (got == expected ? "OK (read matches write)" : "MISMATCH")
                  << "\n\n";
    }

    // ---- Phase 4: an out-of-range access returns an error ------------------
    std::cout << "[D] Read past end of device (should fail)\n";
    {
        SubmissionEntry cmd{};
        cmd.opcode = kNvmRead;
        cmd.command_id = 4;
        cmd.nsid = 1;
        cmd.prp1 = read_buf;
        cmd.cdw10 = static_cast<std::uint32_t>(ctrl.capacity_blocks());  // == N
        cmd.cdw12 = 0;
        CompletionEntry cqe = drv.SubmitAndWait(cmd);
        std::cout << "    status = " << StatusName(cqe.status >> 1)
                  << " (expected LBA_OUT_OF_RANGE)\n\n";
    }

    std::cout << "=== All NVMe demos finished successfully ===\n";
    return 0;
}
