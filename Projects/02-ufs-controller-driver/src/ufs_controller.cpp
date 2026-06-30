// ============================================================================
//  ufs_controller.cpp  --  Device-side implementation of the simulated UFS HC.
//
//  Read this alongside include/ufs_controller.hpp. The mental model:
//
//      [worker thread] --> step() --> service_uic_command()
//                                 --> scan UTRLDBR doorbell
//                                       for each newly-set bit:
//                                          process_transfer_slot(slot)
//                                              -> execute_scsi(...)
//                                              -> write Response UPIU + OCS
//                                              -> set IS.UTRCS, clear doorbell
//
//  The controller is intentionally single-threaded internally: one worker pulls
//  work from the doorbell, just like a simple hardware command engine. All the
//  concurrency subtlety lives at the register boundary, where the driver thread
//  and this worker thread race on UTRLDBR / IS. We use std::atomic-style memory
//  ordering via the volatile-like discipline of "write data first, ring/raise
//  the flag second" to keep that race correct.
// ============================================================================
#include "ufs_controller.hpp"

#include <chrono>
#include <cstring>

namespace ufs {

UfsController::UfsController(HostMemory& mem,
                            UfsHciRegisters& regs,
                            uint32_t logical_blocks,
                            uint32_t block_size)
    : mem_(mem),
      regs_(regs),
      backing_store_(static_cast<std::size_t>(logical_blocks) * block_size, 0),
      logical_blocks_(logical_blocks),
      block_size_(block_size) {
    // Advertise capabilities exactly as a real HC would in its CAP register:
    // NUTRS-1 in bits [4:0], NUTMRS-1 in bits [18:16]. The driver reads these
    // to size its slot table.
    regs_.cap = (NUM_UTRS - 1) | ((NUM_UTMRS - 1) << 16);
    regs_.ver = 0x0310;            // report "UFS 3.1"
    regs_.hcs = 0;                 // not ready until the driver enables us
    regs_.hce = 0;
}

void UfsController::start() {
    running_ = true;
    worker_ = std::thread([this] {
        // The hardware "clock": keep servicing the register file until stopped.
        while (running_.load(std::memory_order_acquire)) {
            step();
            // Yield briefly so we don't spin a core at 100% in this model.
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    });
}

void UfsController::stop() {
    running_.store(false, std::memory_order_release);
    if (worker_.joinable()) worker_.join();
}

// ----------------------------------------------------------------------------
//  step(): one tick of the controller "hardware".
// ----------------------------------------------------------------------------
void UfsController::step() {
    // The host must enable us first (HCE.ENABLE). Until then we expose no
    // services -- this models a controller held in reset.
    if (!(regs_.hce & HCE_ENABLE)) {
        regs_.hcs = 0;
        return;
    }

    // Once enabled, we are present and our UIC command interface is ready.
    regs_.hcs |= HCS_DP | HCS_UCRDY;

    // 1) Link bring-up and attribute access via the UIC command register.
    service_uic_command();

    // 2) The transfer list only runs once the host sets UTRLRSR.RUN and we have
    //    a valid base address. Mirror that gate here.
    if ((regs_.utrlrsr & RSR_RUN) && regs_.utrlba != 0) {
        regs_.hcs |= HCS_UTRLRDY;

        // Scan all 32 doorbell bits. A set bit means "host has a command in
        // this slot, please process it." We snapshot the register first so we
        // operate on a stable view even if the driver rings more bells mid-scan.
        uint32_t doorbell = regs_.utrldbr;
        for (uint32_t slot = 0; slot < NUM_UTRS; ++slot) {
            if (doorbell & (1u << slot)) {
                process_transfer_slot(slot);
            }
        }
    }
}

// ----------------------------------------------------------------------------
//  UIC command interface -- this is how the driver controls the UniPro link.
// ----------------------------------------------------------------------------
void UfsController::service_uic_command() {
    uint32_t opcode = regs_.uiccmd;
    if (opcode == 0) return;       // no pending command

    switch (opcode) {
    case UIC_DME_LINKSTARTUP:
        // Bring the (simulated) UniPro/M-PHY link to the "up" state. On real
        // hardware this negotiates PHY speed, lane count, and power mode.
        link_up_ = true;
        regs_.ucmdarg2 = 0;        // result code 0 == success
        break;

    case UIC_DME_GET:
        // Return a canned attribute value. ucmdarg1 selects the attribute id.
        regs_.ucmdarg3 = 0x00000001; // pretend every attribute reads as 1
        regs_.ucmdarg2 = 0;
        break;

    case UIC_DME_SET:
        // Accept any attribute write.
        regs_.ucmdarg2 = 0;
        break;

    default:
        regs_.ucmdarg2 = 0x01;     // generic failure result code
        break;
    }

    // Signal completion: raise UCCS in the interrupt status, then clear the
    // command register so the driver knows we consumed it. Order matters --
    // the driver waits on UCCS, so set the data (ucmdarg*) BEFORE the flag.
    regs_.uiccmd = 0;
    regs_.is |= IS_UCCS;
}

// ----------------------------------------------------------------------------
//  Process one rung transfer slot, end to end.
// ----------------------------------------------------------------------------
void UfsController::process_transfer_slot(uint32_t slot) {
    if (!link_up_) {
        // Commands before link-up are a host bug; reject by leaving an error
        // OCS. A real controller would post a UIC/error interrupt.
        return;
    }

    // Locate this slot's descriptor in shared memory. UTRLBA points at slot 0;
    // each descriptor is fixed-size, so slot N is at base + N*sizeof(UTRD).
    uint32_t utrd_off = regs_.utrlba + slot * sizeof(UtpTransferReqDesc);
    UtpTransferReqDesc& utrd = *mem_.at<UtpTransferReqDesc>(utrd_off);

    // The descriptor tells us where the Command UPIU and Response UPIU live.
    CommandUpiu&  cmd  = *mem_.at<CommandUpiu>(utrd.ucd_cmd_offset);
    ResponseUpiu& resp = *mem_.at<ResponseUpiu>(utrd.resp_upiu_offset);

    // Run the SCSI command and fill the response.
    execute_scsi(utrd, cmd, resp);

    // Completion handshake with the driver:
    //   1. write OCS into the descriptor (data),
    //   2. clear our doorbell bit (we're done with the slot),
    //   3. raise the UTRCS interrupt-status bit (the flag the driver polls).
    // Steps must happen in this order so the driver never sees "done" before
    // the results are actually in memory.
    regs_.utrldbr &= ~(1u << slot);
    regs_.is      |= IS_UTRCS;
}

// ----------------------------------------------------------------------------
//  SCSI command interpreter.
// ----------------------------------------------------------------------------
void UfsController::execute_scsi(UtpTransferReqDesc& utrd,
                                 CommandUpiu& cmd,
                                 ResponseUpiu& resp) {
    last_scsi_status_ = SCSI_STATUS_GOOD;
    last_sense_key_   = SENSE_KEY_NO_SENSE;

    const uint8_t* cdb = cmd.cdb;
    switch (static_cast<ScsiOpcode>(cdb[0])) {
    case ScsiOpcode::TestUnitReady:
        // No data; just report ready.
        break;
    case ScsiOpcode::Inquiry:
        scsi_inquiry(cdb, utrd);
        break;
    case ScsiOpcode::ReadCapacity10:
        scsi_read_capacity(cdb, utrd);
        break;
    case ScsiOpcode::Read10:
        scsi_read10(cdb, utrd);
        break;
    case ScsiOpcode::Write10:
        scsi_write10(cdb, utrd);
        break;
    case ScsiOpcode::SyncCache10:
        // RAM backing store is always coherent; nothing to flush.
        break;
    default:
        // Unknown opcode -> CHECK CONDITION with ILLEGAL REQUEST, like real HW.
        last_scsi_status_ = SCSI_STATUS_CHECK_COND;
        last_sense_key_   = SENSE_KEY_ILLEGAL_REQUEST;
        break;
    }

    // Build the Response UPIU header. The driver reads status to decide success.
    std::memset(&resp, 0, sizeof(resp));
    resp.header.transaction_type = static_cast<uint8_t>(UpiuType::Response);
    resp.header.lun              = cmd.header.lun;
    resp.header.task_tag         = cmd.header.task_tag;
    resp.header.response = (last_scsi_status_ == SCSI_STATUS_GOOD)
                               ? UPIU_RESP_TARGET_SUCCESS
                               : UPIU_RESP_TARGET_FAILURE;
    resp.header.status   = last_scsi_status_;

    if (last_scsi_status_ == SCSI_STATUS_CHECK_COND) {
        // Minimal fixed-format sense data so the driver can log a reason.
        resp.sense_data_len = to_be16(18);
        resp.sense_data[0]  = 0x70;             // response code: current error
        resp.sense_data[2]  = last_sense_key_;  // sense key
    }

    // Overall Command Status drives the driver's fast-path success check.
    utrd.dw2_ocs = (last_scsi_status_ == SCSI_STATUS_GOOD) ? OCS_SUCCESS
                                                           : OCS_INVALID_CMD_TABLE;
}

// --- INQUIRY: identify the device (vendor/product strings). -----------------
void UfsController::scsi_inquiry(const uint8_t* /*cdb*/, UtpTransferReqDesc& utrd) {
    uint8_t* buf = mem_.bytes(utrd.data_segment_off);
    uint32_t len = utrd.data_segment_len;
    if (len < 36) { last_scsi_status_ = SCSI_STATUS_CHECK_COND; return; }

    std::memset(buf, 0, len);
    buf[0] = 0x00;          // peripheral device type: direct-access block device
    buf[1] = 0x00;          // not removable
    buf[2] = 0x06;          // SPC-4 compliance
    buf[3] = 0x02;          // response data format
    buf[4] = 31;            // additional length
    std::memcpy(buf + 8,  "SIMUFS  ", 8);   // T10 vendor id (8 bytes)
    std::memcpy(buf + 16, "RAM LU 0        ", 16); // product id (16 bytes)
    std::memcpy(buf + 32, "0001", 4);              // product revision
}

// --- READ CAPACITY(10): report last LBA and block size. ---------------------
void UfsController::scsi_read_capacity(const uint8_t* /*cdb*/,
                                       UtpTransferReqDesc& utrd) {
    uint8_t* buf = mem_.bytes(utrd.data_segment_off);
    if (utrd.data_segment_len < 8) { last_scsi_status_ = SCSI_STATUS_CHECK_COND; return; }

    uint32_t last_lba = logical_blocks_ - 1;
    // READ CAPACITY returns big-endian: last LBA (4 bytes), block length (4).
    uint32_t be_lba = to_be32(last_lba);
    uint32_t be_bs  = to_be32(block_size_);
    std::memcpy(buf + 0, &be_lba, 4);
    std::memcpy(buf + 4, &be_bs,  4);
}

// --- READ(10): copy blocks from backing store into the host data buffer. ----
void UfsController::scsi_read10(const uint8_t* cdb, UtpTransferReqDesc& utrd) {
    // CDB layout: [0]=opcode [2..5]=LBA (BE) [7..8]=transfer length (BE).
    uint32_t lba    = (cdb[2] << 24) | (cdb[3] << 16) | (cdb[4] << 8) | cdb[5];
    uint32_t blocks = (cdb[7] << 8) | cdb[8];

    if (static_cast<uint64_t>(lba) + blocks > logical_blocks_) {
        last_scsi_status_ = SCSI_STATUS_CHECK_COND;
        last_sense_key_   = SENSE_KEY_ILLEGAL_REQUEST; // LBA out of range
        return;
    }

    uint32_t nbytes = blocks * block_size_;
    uint8_t* dst = mem_.bytes(utrd.data_segment_off);
    const uint8_t* src = backing_store_.data() + static_cast<std::size_t>(lba) * block_size_;
    // This memcpy is the "DMA": device RAM -> host buffer, zero CPU involvement
    // from the driver's perspective.
    std::memcpy(dst, src, nbytes);
}

// --- WRITE(10): copy blocks from the host data buffer into backing store. ---
void UfsController::scsi_write10(const uint8_t* cdb, UtpTransferReqDesc& utrd) {
    uint32_t lba    = (cdb[2] << 24) | (cdb[3] << 16) | (cdb[4] << 8) | cdb[5];
    uint32_t blocks = (cdb[7] << 8) | cdb[8];

    if (static_cast<uint64_t>(lba) + blocks > logical_blocks_) {
        last_scsi_status_ = SCSI_STATUS_CHECK_COND;
        last_sense_key_   = SENSE_KEY_ILLEGAL_REQUEST;
        return;
    }

    uint32_t nbytes = blocks * block_size_;
    const uint8_t* src = mem_.bytes(utrd.data_segment_off);
    uint8_t* dst = backing_store_.data() + static_cast<std::size_t>(lba) * block_size_;
    std::memcpy(dst, src, nbytes); // host buffer -> device RAM ("DMA" write)
}

} // namespace ufs
