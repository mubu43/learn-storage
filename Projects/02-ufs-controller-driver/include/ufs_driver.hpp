// ============================================================================
//  ufs_driver.hpp  --  The simulated UFS *host driver* (the OS/initiator side).
//
//  This is the software that, on a real system, would live in the Linux kernel
//  as drivers/ufs/ or in a UEFI/firmware storage stack. Its job is to turn a
//  high-level request ("read 8 blocks starting at LBA 100") into the precise
//  sequence of MMIO register writes and shared-memory descriptor setups that
//  the hardware contract (ufshci.hpp) demands.
//
//  The driver NEVER touches the controller's internals. It only:
//    1. writes to the MMIO registers (regs_),
//    2. lays out descriptors and UPIUs in shared host memory (mem_),
//    3. rings the doorbell and waits for the completion bit.
//
//  That discipline is what makes the model educational: everything the driver
//  does here is something a real UFS driver also does.
// ============================================================================
#pragma once

#include "ufshci.hpp"
#include "upiu.hpp"
#include "host_memory.hpp"

#include <cstdint>
#include <vector>
#include <string>

namespace ufs {

class UfsDriver {
public:
    UfsDriver(HostMemory& mem, UfsHciRegisters& regs);

    // Full power-on sequence: enable the HC, bring the UniPro link up via UIC
    // commands, and arm the transfer request list. Mirrors what a real driver
    // does in its .probe()/controller-init path. Returns false on timeout.
    bool initialize();

    // High-level block API the rest of an OS would call. Each returns true on
    // GOOD status. Data is copied to/from the caller's buffer through the
    // shared arena (the zero-copy data path inside the model).
    bool read (uint32_t lba, uint32_t num_blocks, uint8_t* out);
    bool write(uint32_t lba, uint32_t num_blocks, const uint8_t* in);

    // SCSI discovery helpers used during enumeration.
    bool inquiry(std::string& vendor, std::string& product);
    bool read_capacity(uint32_t& last_lba, uint32_t& block_size);

private:
    // Allocate the descriptor + UPIU memory for one in-flight command in a
    // free doorbell slot, build the CDB, ring the doorbell, and block until the
    // controller posts completion. Returns the slot's OCS (0 == success).
    uint32_t submit_scsi(const uint8_t cdb[16],
                         uint32_t data_dir,         // UTRD_DD_*
                         uint32_t data_offset,      // arena offset of data buf
                         uint32_t data_len);

    // Send one UIC command and wait for UCCS (UIC command completion).
    bool issue_uic(uint32_t opcode, uint32_t arg1 = 0, uint32_t arg3 = 0);

    // Find the lowest free transfer slot (clear bit in the doorbell register).
    int alloc_slot();

    HostMemory&      mem_;
    UfsHciRegisters& regs_;

    // Base offset (in the arena) of the UTRD array the controller reads.
    uint32_t utrl_base_ = 0;

    // Per-slot scratch buffers for command/response UPIUs, allocated once.
    struct SlotMem {
        uint32_t cmd_upiu_off  = 0;
        uint32_t resp_upiu_off = 0;
        bool     in_use        = false;
    };
    std::vector<SlotMem> slots_;

    uint32_t block_size_ = 512; // learned from READ CAPACITY during init
};

} // namespace ufs
