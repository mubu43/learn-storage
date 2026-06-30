// ============================================================================
//  ufs_driver.cpp  --  Host-side implementation of the simulated UFS driver.
//
//  Read this alongside include/ufs_driver.hpp. This file shows, concretely, the
//  work a real UFS host driver performs for every command:
//
//      build CDB  ->  lay out Command UPIU + Response UPIU in host memory
//                 ->  fill a UTRD descriptor pointing at them
//                 ->  ring the doorbell (UTRLDBR bit for the slot)
//                 ->  wait for IS.UTRCS and the descriptor's OCS
//                 ->  read the Response UPIU / data buffer
//
//  Because the controller runs on its own thread, "wait" here is a busy-poll on
//  the shared registers -- the model's stand-in for either interrupt-driven or
//  polling completion. Keeping it explicit makes the host/device handshake
//  visible instead of hidden behind an OS abstraction.
// ============================================================================
#include "ufs_driver.hpp"

#include <chrono>
#include <thread>
#include <cstring>

namespace ufs {

namespace {
// A bounded spin-wait used while waiting on the controller. Returns false if
// the predicate never became true (models a hardware timeout -> error path).
template <typename Pred>
bool wait_for(Pred pred, int max_iterations = 1'000'000) {
    for (int i = 0; i < max_iterations; ++i) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::microseconds(10));
    }
    return false;
}
} // namespace

UfsDriver::UfsDriver(HostMemory& mem, UfsHciRegisters& regs)
    : mem_(mem), regs_(regs) {}

// ----------------------------------------------------------------------------
//  initialize(): the controller bring-up sequence.
// ----------------------------------------------------------------------------
bool UfsDriver::initialize() {
    // 1) Enable the host controller (HCE.ENABLE) and wait for it to report
    //    "device present" + "UIC ready". This is the very first thing a real
    //    driver's probe() does.
    regs_.hce |= HCE_ENABLE;
    if (!wait_for([&] { return (regs_.hcs & (HCS_DP | HCS_UCRDY)) ==
                                (HCS_DP | HCS_UCRDY); })) {
        return false;
    }

    // 2) Bring the UniPro/M-PHY link up with DME_LINKSTARTUP. Without a live
    //    link the controller will refuse to run transfer commands.
    if (!issue_uic(UIC_DME_LINKSTARTUP)) return false;

    // 3) Size our slot table from the controller's CAP register (NUTRS).
    uint32_t nutrs = (regs_.cap & 0x1F) + 1;
    slots_.resize(nutrs);

    // 4) Allocate the UTRD descriptor array in shared memory and point the
    //    controller at it via UTRLBA/UTRLBAU. Allocate per-slot UPIU scratch.
    utrl_base_ = mem_.alloc(nutrs * sizeof(UtpTransferReqDesc), 1024);
    regs_.utrlba  = utrl_base_;
    regs_.utrlbau = 0;
    for (uint32_t i = 0; i < nutrs; ++i) {
        slots_[i].cmd_upiu_off  = mem_.alloc(sizeof(CommandUpiu), 8);
        slots_[i].resp_upiu_off = mem_.alloc(sizeof(ResponseUpiu), 8);
        slots_[i].in_use        = false;
    }

    // 5) Start the transfer request list (UTRLRSR.RUN) and wait for the
    //    controller to acknowledge readiness.
    regs_.utrlrsr |= RSR_RUN;
    if (!wait_for([&] { return regs_.hcs & HCS_UTRLRDY; })) return false;

    // 6) Learn the geometry so read()/write() can size data buffers correctly.
    uint32_t last_lba = 0, bs = 0;
    if (read_capacity(last_lba, bs)) block_size_ = bs;
    return true;
}

// ----------------------------------------------------------------------------
//  UIC command helper.
// ----------------------------------------------------------------------------
bool UfsDriver::issue_uic(uint32_t opcode, uint32_t arg1, uint32_t arg3) {
    // Make sure the controller is ready to accept a UIC command.
    if (!wait_for([&] { return regs_.hcs & HCS_UCRDY; })) return false;

    regs_.is = IS_UCCS;            // clear any stale completion (W1C semantics)
    regs_.ucmdarg1 = arg1;
    regs_.ucmdarg3 = arg3;
    regs_.uiccmd   = opcode;       // writing the opcode "rings" the UIC engine

    // Wait for UIC Command Completion Status, then check the result code.
    if (!wait_for([&] { return regs_.is & IS_UCCS; })) return false;
    regs_.is = IS_UCCS;            // acknowledge (write-1-to-clear)
    return regs_.ucmdarg2 == 0;    // arg2 == 0 means success
}

// ----------------------------------------------------------------------------
//  Slot allocation: find a free transfer slot whose doorbell bit is clear.
// ----------------------------------------------------------------------------
int UfsDriver::alloc_slot() {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].in_use && !(regs_.utrldbr & (1u << i))) {
            slots_[i].in_use = true;
            return static_cast<int>(i);
        }
    }
    return -1; // queue full -- caller should retry/back off
}

// ----------------------------------------------------------------------------
//  submit_scsi(): the core per-command submission path.
// ----------------------------------------------------------------------------
uint32_t UfsDriver::submit_scsi(const uint8_t cdb[16],
                                uint32_t data_dir,
                                uint32_t data_offset,
                                uint32_t data_len) {
    int slot = alloc_slot();
    if (slot < 0) return OCS_INVALID_CMD_TABLE;

    SlotMem& sm = slots_[slot];

    // 1) Build the Command UPIU carrying the SCSI CDB.
    CommandUpiu& cmd = *mem_.at<CommandUpiu>(sm.cmd_upiu_off);
    std::memset(&cmd, 0, sizeof(cmd));
    cmd.header.transaction_type = static_cast<uint8_t>(UpiuType::Command);
    cmd.header.lun              = 0;            // single LU in this model
    cmd.header.task_tag         = static_cast<uint8_t>(slot);
    cmd.expected_data_len       = to_be32(data_len);
    std::memcpy(cmd.cdb, cdb, 16);

    // 2) Pre-clear the Response UPIU's OCS sentinel so we can detect completion.
    UtpTransferReqDesc& utrd = *mem_.at<UtpTransferReqDesc>(
        utrl_base_ + slot * sizeof(UtpTransferReqDesc));
    std::memset(&utrd, 0, sizeof(utrd));
    utrd.dw0_ct_flags     = data_dir;
    utrd.dw2_ocs          = OCS_INVALID_OCS;   // "not completed yet" sentinel
    utrd.ucd_cmd_offset   = sm.cmd_upiu_off;
    utrd.resp_upiu_offset = sm.resp_upiu_off;
    utrd.resp_upiu_len    = sizeof(ResponseUpiu);
    utrd.data_segment_off = data_offset;
    utrd.data_segment_len = data_len;

    // 3) Ring the doorbell: set this slot's bit. The controller's worker thread
    //    will notice it and start processing. This single register write is the
    //    moment the command becomes the hardware's responsibility.
    regs_.is = IS_UTRCS;                        // clear stale completion bit
    regs_.utrldbr |= (1u << slot);

    // 4) Wait until the controller clears our doorbell bit AND writes a real
    //    OCS. We check both to avoid a torn read where the bit is cleared but
    //    the OCS hasn't landed yet.
    bool ok = wait_for([&] {
        return !(regs_.utrldbr & (1u << slot)) &&
               utrd.dw2_ocs != OCS_INVALID_OCS;
    });

    uint32_t ocs = ok ? utrd.dw2_ocs : OCS_INVALID_OCS;
    sm.in_use = false;                          // release the slot
    return ocs;
}

// ----------------------------------------------------------------------------
//  Public block API.
// ----------------------------------------------------------------------------
bool UfsDriver::read(uint32_t lba, uint32_t num_blocks, uint8_t* out) {
    uint32_t nbytes = num_blocks * block_size_;
    uint32_t buf = mem_.alloc(nbytes, 512);     // bounce buffer in the arena

    uint8_t cdb[16] = {0};
    cdb[0] = static_cast<uint8_t>(ScsiOpcode::Read10);
    cdb[2] = (lba >> 24) & 0xFF; cdb[3] = (lba >> 16) & 0xFF;
    cdb[4] = (lba >> 8)  & 0xFF; cdb[5] = lba & 0xFF;
    cdb[7] = (num_blocks >> 8) & 0xFF; cdb[8] = num_blocks & 0xFF;

    uint32_t ocs = submit_scsi(cdb, UTRD_DD_TO_HOST, buf, nbytes);
    if (ocs != OCS_SUCCESS) return false;

    std::memcpy(out, mem_.bytes(buf), nbytes);  // copy completed READ data out
    return true;
}

bool UfsDriver::write(uint32_t lba, uint32_t num_blocks, const uint8_t* in) {
    uint32_t nbytes = num_blocks * block_size_;
    uint32_t buf = mem_.alloc(nbytes, 512);
    std::memcpy(mem_.bytes(buf), in, nbytes);   // stage data for the device

    uint8_t cdb[16] = {0};
    cdb[0] = static_cast<uint8_t>(ScsiOpcode::Write10);
    cdb[2] = (lba >> 24) & 0xFF; cdb[3] = (lba >> 16) & 0xFF;
    cdb[4] = (lba >> 8)  & 0xFF; cdb[5] = lba & 0xFF;
    cdb[7] = (num_blocks >> 8) & 0xFF; cdb[8] = num_blocks & 0xFF;

    return submit_scsi(cdb, UTRD_DD_TO_DEVICE, buf, nbytes) == OCS_SUCCESS;
}

bool UfsDriver::inquiry(std::string& vendor, std::string& product) {
    uint32_t buf = mem_.alloc(96, 512);
    uint8_t cdb[16] = {0};
    cdb[0] = static_cast<uint8_t>(ScsiOpcode::Inquiry);
    cdb[4] = 96;                                 // allocation length

    if (submit_scsi(cdb, UTRD_DD_TO_HOST, buf, 96) != OCS_SUCCESS) return false;
    const char* p = reinterpret_cast<const char*>(mem_.bytes(buf));
    vendor.assign(p + 8, 8);
    product.assign(p + 16, 16);
    return true;
}

bool UfsDriver::read_capacity(uint32_t& last_lba, uint32_t& block_size) {
    uint32_t buf = mem_.alloc(8, 512);
    uint8_t cdb[16] = {0};
    cdb[0] = static_cast<uint8_t>(ScsiOpcode::ReadCapacity10);

    if (submit_scsi(cdb, UTRD_DD_TO_HOST, buf, 8) != OCS_SUCCESS) return false;
    const uint8_t* p = mem_.bytes(buf);
    uint32_t be_lba, be_bs;
    std::memcpy(&be_lba, p + 0, 4);
    std::memcpy(&be_bs,  p + 4, 4);
    last_lba   = from_be32(be_lba);
    block_size = from_be32(be_bs);
    return true;
}

} // namespace ufs
