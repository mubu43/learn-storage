// ============================================================================
//  ufs_controller.hpp  --  The simulated UFS *device* (host controller + LU).
//
//  This is the "silicon" side of the model. It owns:
//    * the MMIO register file (UfsHciRegisters) that the driver pokes at,
//    * a backing store for one Logical Unit (a RAM-backed disk),
//    * the UniPro/M-PHY link state machine (brought up via UIC commands).
//
//  In real hardware all of this runs autonomously relative to the CPU. We model
//  that with an explicit step()/run() pump: each call represents the controller
//  noticing doorbell rings and servicing them. A background thread (started by
//  start()) drives the pump so the driver can issue commands and see them
//  complete asynchronously -- just like interrupt/polling completion on HW.
// ============================================================================
#pragma once

#include "ufshci.hpp"
#include "upiu.hpp"
#include "host_memory.hpp"

#include <atomic>
#include <thread>
#include <vector>
#include <cstdint>

namespace ufs {

class UfsController {
public:
    // logical_blocks * block_size bytes of RAM-backed storage for LUN 0.
    UfsController(HostMemory& mem,
                  UfsHciRegisters& regs,
                  uint32_t logical_blocks = 4096,
                  uint32_t block_size     = 512);

    // Start/stop the autonomous controller "hardware" thread.
    void start();
    void stop();

    // One iteration of the controller's work loop: handle UIC commands, then
    // scan the transfer doorbell for newly-rung slots and process them. Exposed
    // publicly so tests can single-step the device deterministically.
    void step();

    uint32_t block_size()     const { return block_size_; }
    uint32_t logical_blocks() const { return logical_blocks_; }

private:
    // --- Link bring-up: services the UIC command register (UICCMD). ---------
    void service_uic_command();

    // --- Transfer path: process one rung UTRD slot end-to-end. --------------
    void process_transfer_slot(uint32_t slot);

    // --- SCSI command interpreter: the heart of the device. -----------------
    //  Reads the CDB from the Command UPIU, performs the data movement against
    //  the RAM backing store, and fills in the Response UPIU + OCS.
    void execute_scsi(UtpTransferReqDesc& utrd,
                      CommandUpiu& cmd,
                      ResponseUpiu& resp);

    // Individual SCSI handlers (kept tiny and readable on purpose).
    void scsi_inquiry      (const uint8_t* cdb, UtpTransferReqDesc& utrd);
    void scsi_read_capacity(const uint8_t* cdb, UtpTransferReqDesc& utrd);
    void scsi_read10       (const uint8_t* cdb, UtpTransferReqDesc& utrd);
    void scsi_write10      (const uint8_t* cdb, UtpTransferReqDesc& utrd);

    HostMemory&      mem_;
    UfsHciRegisters& regs_;

    std::vector<uint8_t> backing_store_; // the actual bytes of the LU
    uint32_t             logical_blocks_;
    uint32_t             block_size_;

    bool                 link_up_ = false; // set after DME_LINKSTARTUP
    std::thread          worker_;
    std::atomic<bool>    running_{false};

    // Result of the most recent SCSI command, consumed when building the
    // Response UPIU. Keeps execute_scsi handlers free of UPIU plumbing.
    uint8_t  last_scsi_status_ = SCSI_STATUS_GOOD;
    uint8_t  last_sense_key_   = SENSE_KEY_NO_SENSE;
};

} // namespace ufs
