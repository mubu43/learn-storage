// =============================================================================
//  nvme_controller.cpp  -  implementation of the emulated NVMe controller.
// =============================================================================
#include "nvme_controller.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace nvme {

NvmeController::NvmeController(HostMemory& host, std::uint64_t capacity_blocks)
    : host_(host),
      capacity_blocks_(capacity_blocks),
      media_(static_cast<std::size_t>(capacity_blocks * kLbaSize), 0u) {
    // Advertise capabilities. MQES (Max Queue Entries Supported) is stored as
    // a zero-based value in CAP[15:0]; we support up to 1024 entries.
    constexpr std::uint64_t kMqes = 1024 - 1;
    cap_.store(kMqes);

    // Start the controller's autonomous processing thread. It will idle until
    // the driver enables the controller (CC.EN) and sets up the admin queues.
    running_.store(true);
    thread_ = std::thread(&NvmeController::ControllerThread, this);
}

NvmeController::~NvmeController() {
    running_.store(false);
    if (thread_.joinable()) thread_.join();
}

// -----------------------------------------------------------------------------
//  MMIO register interface.
// -----------------------------------------------------------------------------
std::uint64_t NvmeController::RegRead(std::uint32_t offset) const {
    switch (offset) {
        case kRegCAP:  return cap_.load();
        case kRegVS:   return 0x00010400;  // NVMe version 1.4.0.
        case kRegCC:   return cc_.load();
        case kRegCSTS: return csts_.load();
        case kRegAQA:  return aqa_.load();
        case kRegASQ:  return asq_.load();
        case kRegACQ:  return acq_.load();
        default:       return 0;
    }
}

void NvmeController::RegWrite(std::uint32_t offset, std::uint64_t value) {
    switch (offset) {
        case kRegCC:   cc_.store(static_cast<std::uint32_t>(value));  break;
        case kRegAQA:  aqa_.store(static_cast<std::uint32_t>(value)); break;
        case kRegASQ:  asq_.store(value); break;
        case kRegACQ:  acq_.store(value); break;
        default: break;  // CAP/CSTS/VS are read-only from the driver's side.
    }
}

void NvmeController::RingDoorbell(std::uint32_t /*qid*/, bool is_submission,
                                 std::uint32_t value) {
    // The doorbell is how the driver tells the hardware "the queue moved".
    if (is_submission)
        sq_tail_.store(value);   // new submission tail: commands are waiting.
    else
        cq_head_.store(value);   // driver consumed completions up to here.
}

void NvmeController::WaitUntilReady() const {
    while ((csts_.load() & kCSTS_RDY) == 0) {
        std::this_thread::yield();
    }
}

// -----------------------------------------------------------------------------
//  Controller thread: the heart of the emulation.
// -----------------------------------------------------------------------------
void NvmeController::ControllerThread() {
    bool initialized = false;

    while (running_.load()) {
        const std::uint32_t cc = cc_.load();

        // Step 1: wait for the driver to enable us, then latch the admin queue
        // configuration and announce readiness via CSTS.RDY.
        if (!initialized) {
            if (cc & kCC_EN) {
                const std::uint32_t aqa = aqa_.load();
                // AQA: [11:0]=ASQS (admin SQ size, zero-based),
                //      [27:16]=ACQS (admin CQ size, zero-based).
                sq_depth_ = (aqa & 0xFFF) + 1;
                cq_depth_ = ((aqa >> 16) & 0xFFF) + 1;
                sq_head_ = 0;
                cq_tail_ = 0;
                cq_phase_ = 1;
                initialized = true;
                csts_.fetch_or(kCSTS_RDY);  // CSTS.RDY = 1 -> "ready".
            } else {
                std::this_thread::yield();
                continue;
            }
        }

        // Step 2: if the driver cleared CC.EN, perform a controller reset.
        if (!(cc & kCC_EN)) {
            csts_.fetch_and(~kCSTS_RDY);
            initialized = false;
            continue;
        }

        // Step 3: poll the submission doorbell. If the tail moved ahead of our
        // head, there are new commands to process.
        if (sq_head_ != sq_tail_.load()) {
            DrainAdminQueue();
        } else {
            std::this_thread::yield();
        }
    }
}

void NvmeController::DrainAdminQueue() {
    while (sq_head_ != sq_tail_.load()) {
        // DMA-fetch the 64-byte command from host memory at SQ[head].
        const PhysAddr sqe_addr =
            asq_.load() + static_cast<PhysAddr>(sq_head_) * kSqEntrySize;
        SubmissionEntry cmd{};
        host_.DmaRead(sqe_addr, &cmd, sizeof(cmd));

        // Decode + execute, then post the completion.
        std::uint32_t result = 0;
        const std::uint16_t status = Execute(cmd, result);
        PostCompletion(cmd, status, result);

        // Advance the (circular) submission head.
        sq_head_ = (sq_head_ + 1) % sq_depth_;
    }
}

std::uint16_t NvmeController::Execute(const SubmissionEntry& cmd,
                                      std::uint32_t& result) {
    result = 0;
    switch (cmd.opcode) {
        case kAdminIdentify: return DoIdentify(cmd);
        case kNvmRead:       return DoRead(cmd);
        case kNvmWrite:      return DoWrite(cmd);
        default:             return kStatusInvalidOpcode;
    }
}

std::uint16_t NvmeController::DoIdentify(const SubmissionEntry& cmd) {
    // CNS (Controller or Namespace Structure) lives in CDW10[7:0].
    const std::uint8_t cns = static_cast<std::uint8_t>(cmd.cdw10 & 0xFF);
    if (cns != 0x01) {
        return kStatusInvalidField;  // we only implement Identify Controller.
    }

    IdentifyController id{};
    std::memset(&id, 0, sizeof(id));
    id.vid = 0x1234;
    id.ssvid = 0x1234;

    auto fill = [](auto& field, const char* text) {
        std::memset(field.data(), ' ', field.size());          // space pad.
        const std::size_t n = std::min(field.size(), std::strlen(text));
        std::memcpy(field.data(), text, n);
    };
    fill(id.serial, "ROADMAP-SN-0001");
    fill(id.model, "Emulated NVMe Controller (Stage 3)");
    fill(id.firmware, "1.0");

    // DMA the 4 KiB Identify payload into the driver's buffer at PRP1.
    host_.DmaWrite(cmd.prp1, &id, sizeof(id));
    return kStatusSuccess;
}

std::uint16_t NvmeController::DoRead(const SubmissionEntry& cmd) {
    if (cmd.nsid != 1) return kStatusInvalidField;

    const std::uint64_t slba =
        static_cast<std::uint64_t>(cmd.cdw10) |
        (static_cast<std::uint64_t>(cmd.cdw11) << 32);
    const std::uint64_t nblocks = static_cast<std::uint64_t>(cmd.cdw12) + 1;

    if (slba + nblocks > capacity_blocks_) return kStatusLbaOutOfRange;

    const std::size_t bytes = static_cast<std::size_t>(nblocks) * kLbaSize;
    // DMA the data FROM our media TO the host buffer described by PRP1.
    host_.DmaWrite(cmd.prp1, media_.data() + slba * kLbaSize, bytes);
    return kStatusSuccess;
}

std::uint16_t NvmeController::DoWrite(const SubmissionEntry& cmd) {
    if (cmd.nsid != 1) return kStatusInvalidField;

    const std::uint64_t slba =
        static_cast<std::uint64_t>(cmd.cdw10) |
        (static_cast<std::uint64_t>(cmd.cdw11) << 32);
    const std::uint64_t nblocks = static_cast<std::uint64_t>(cmd.cdw12) + 1;

    if (slba + nblocks > capacity_blocks_) return kStatusLbaOutOfRange;

    const std::size_t bytes = static_cast<std::size_t>(nblocks) * kLbaSize;
    // DMA the data FROM the host buffer (PRP1) INTO our media.
    host_.DmaRead(cmd.prp1, media_.data() + slba * kLbaSize, bytes);
    return kStatusSuccess;
}

void NvmeController::PostCompletion(const SubmissionEntry& cmd,
                                    std::uint16_t status,
                                    std::uint32_t result) {
    CompletionEntry cqe{};
    cqe.result = result;
    cqe.sq_head = static_cast<std::uint16_t>(sq_head_);
    cqe.sq_id = 0;  // admin queue id.
    cqe.command_id = cmd.command_id;
    // status[15:1] = status code, status[0] = phase tag.
    cqe.status = static_cast<std::uint16_t>((status << 1) | (cq_phase_ & 1));

    const PhysAddr cqe_addr =
        acq_.load() + static_cast<PhysAddr>(cq_tail_) * kCqEntrySize;
    host_.DmaWrite(cqe_addr, &cqe, sizeof(cqe));

    // Advance the circular completion tail; flip the phase tag on wrap so the
    // driver can detect new entries by watching the phase bit toggle.
    cq_tail_ = (cq_tail_ + 1) % cq_depth_;
    if (cq_tail_ == 0) cq_phase_ ^= 1;
}

}  // namespace nvme
