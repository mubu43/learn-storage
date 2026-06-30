// ============================================================================
//  ufshci.hpp  --  UFS Host Controller Interface (UFSHCI) register + structure
//                  definitions for the simulated UFS stack.
//
//  This header is the "hardware contract" between the simulated *controller*
//  (the device side, src/ufs_controller.cpp) and the *driver* (the host/OS
//  side, src/ufs_driver.cpp). In real silicon this contract is defined by the
//  JEDEC UFSHCI specification (JESD223) and a UFS host controller exposes these
//  registers through a PCIe or platform-MMIO BAR.
//
//  We deliberately model it the same way the real spec does:
//
//      Host (driver)                         Device (controller)
//      -------------                         -------------------
//      writes doorbell register   ---->      polls/【interrupt】 doorbell
//      reads  status registers    <----      updates status registers
//      shares descriptor memory   <--->      DMA-reads descriptors & UPIUs
//
//  The key idea a newcomer should take away: the driver and controller never
//  call each other's functions directly. They communicate ONLY through (a) a
//  block of shared "MMIO" registers and (b) a block of shared "host memory"
//  that both sides can read/write. That indirection is exactly what makes this
//  a faithful model of real DMA-based hardware.
// ============================================================================
#pragma once

#include <cstdint>
#include <array>

namespace ufs {

// ----------------------------------------------------------------------------
//  1. UFSHCI Memory-Mapped Register File
// ----------------------------------------------------------------------------
//  On real hardware these live behind a BAR and are accessed with readl()/
//  writel(). Here we model them as a plain struct of 32-bit fields that both
//  the driver and controller hold a pointer to. The offsets in the comments
//  match the JESD223 UFSHCI register map so you can cross-reference the spec.
//
//  Only the registers we actually exercise are modeled; a real controller has
//  many more (UECPA, UECDL, etc. for error counters per UniPro layer).
// ----------------------------------------------------------------------------
struct alignas(64) UfsHciRegisters {
    // --- Capability / version (read-only from the host's perspective) -------
    uint32_t cap;          // 0x00 Controller Capabilities (NUTRS, NUTMRS, ...)
    uint32_t ver;          // 0x08 UFS Version (e.g. 0x0310 for UFS 3.1)

    // --- Interrupt / status -------------------------------------------------
    uint32_t is;           // 0x20 Interrupt Status   (W1C - write-1-to-clear)
    uint32_t ie;           // 0x24 Interrupt Enable

    // --- Host Controller Status / Enable ------------------------------------
    uint32_t hcs;          // 0x30 Host Controller Status (DP, UTRLRDY, UCRDY..)
    uint32_t hce;          // 0x34 Host Controller Enable (write 1 to power on)

    // --- Transfer Request List (the I/O path) -------------------------------
    uint32_t utrlba;       // 0x50 UTP Transfer Req List Base Address  (low 32)
    uint32_t utrlbau;      // 0x54 UTP Transfer Req List Base Address  (high 32)
    uint32_t utrldbr;      // 0x58 UTP Transfer Req List Doorbell  (1 bit / slot)
    uint32_t utrlclr;      // 0x5C UTP Transfer Req List CLeaR
    uint32_t utrlrsr;      // 0x60 UTP Transfer Req List Run-Stop Register

    // --- Task Management Request List (abort / LUN reset, etc.) --------------
    uint32_t utmrlba;      // 0x70 UTP Task Mgmt Req List Base Address (low 32)
    uint32_t utmrlbau;     // 0x74 UTP Task Mgmt Req List Base Address (high 32)
    uint32_t utmrldbr;     // 0x78 UTP Task Mgmt Req List Doorbell
    uint32_t utmrlrsr;     // 0x80 UTP Task Mgmt Req List Run-Stop Register

    // --- UIC command interface (controls the UniPro/M-PHY link) -------------
    uint32_t uiccmd;       // 0x90 UIC Command opcode (DME_LINKSTARTUP, ...)
    uint32_t ucmdarg1;     // 0x94 UIC Command Argument 1 (attribute id)
    uint32_t ucmdarg2;     // 0x98 UIC Command Argument 2 (result code)
    uint32_t ucmdarg3;     // 0x9C UIC Command Argument 3 (attribute value)
};

// --- HCE (Host Controller Enable) bits --------------------------------------
constexpr uint32_t HCE_ENABLE   = 1u << 0;  // host writes 1 to start the HC

// --- HCS (Host Controller Status) bits --------------------------------------
constexpr uint32_t HCS_DP        = 1u << 0; // Device Present
constexpr uint32_t HCS_UTRLRDY   = 1u << 1; // UTP Transfer Req List Ready
constexpr uint32_t HCS_UTMRLRDY  = 1u << 2; // UTP Task Mgmt  Req List Ready
constexpr uint32_t HCS_UCRDY     = 1u << 3; // UIC Command Ready

// --- IS / IE (Interrupt Status / Enable) bits -------------------------------
constexpr uint32_t IS_UTRCS      = 1u << 0; // UTP Transfer Req Completion
constexpr uint32_t IS_UTMRCS     = 1u << 1; // UTP Task Mgmt  Req Completion
constexpr uint32_t IS_UCCS       = 1u << 2; // UIC Command Completion
constexpr uint32_t IS_UE         = 1u << 3; // Fatal device/host error

// --- UTRLRSR / UTMRLRSR run-stop --------------------------------------------
constexpr uint32_t RSR_RUN       = 1u << 0; // 1 = list is running

// --- UIC command opcodes (a tiny subset of the DME command set) -------------
constexpr uint32_t UIC_DME_LINKSTARTUP = 0x16; // bring UniPro link to "up"
constexpr uint32_t UIC_DME_GET         = 0x01; // read a DME attribute
constexpr uint32_t UIC_DME_SET         = 0x02; // write a DME attribute

// --- Sizing of the request lists --------------------------------------------
//  Real controllers support up to 32 transfer slots (NUTRS) and 8 task-mgmt
//  slots (NUTMRS). We keep the same maxima so the doorbell math (one bit per
//  slot in a 32-bit register) maps 1:1 to hardware.
constexpr uint32_t NUM_UTRS  = 32; // transfer request slots
constexpr uint32_t NUM_UTMRS = 8;  // task-management request slots

// ----------------------------------------------------------------------------
//  2. UTP Transfer Request Descriptor (UTRD)
// ----------------------------------------------------------------------------
//  Each doorbell slot points (via the UTRL base address) at one descriptor.
//  The descriptor itself does not carry the SCSI command; it carries *offsets*
//  to the command UPIU, the response UPIU, and the data segment within shared
//  host memory. This is the classic hardware pattern: small fixed descriptors
//  that reference larger variable-length payloads elsewhere in memory.
// ----------------------------------------------------------------------------
struct UtpTransferReqDesc {
    uint32_t dw0_ct_flags;     // command type + DD (data direction) flags
    uint32_t dw1_reserved;
    uint32_t dw2_ocs;          // Overall Command Status (filled by controller)
    uint32_t dw3_reserved;

    // Offsets (in bytes, from the start of shared host memory) and lengths.
    // On real hardware these are physical addresses + DWORD lengths; we use
    // offsets into our HostMemory arena so the model stays pointer-safe.
    uint32_t ucd_cmd_offset;   // where the Command UPIU lives
    uint32_t resp_upiu_offset; // where the controller writes the Response UPIU
    uint16_t resp_upiu_len;    // response UPIU length (DWORDs on HW)
    uint16_t prdt_offset;      // physical region descriptor table offset
    uint16_t prdt_len;         // number of PRDT entries (data fragments)
    uint16_t data_segment_off; // convenience: data buffer offset (this model)
    uint32_t data_segment_len; // convenience: data buffer length in bytes
};

// --- DW0 data-direction (DD) flags ------------------------------------------
constexpr uint32_t UTRD_DD_NONE      = 0u << 0; // no data (e.g. TEST UNIT RDY)
constexpr uint32_t UTRD_DD_TO_DEVICE = 1u << 0; // host -> device (WRITE)
constexpr uint32_t UTRD_DD_TO_HOST   = 2u << 0; // device -> host (READ)

// --- Overall Command Status (OCS) values ------------------------------------
constexpr uint32_t OCS_SUCCESS              = 0x0;
constexpr uint32_t OCS_INVALID_CMD_TABLE    = 0x1;
constexpr uint32_t OCS_INVALID_OCS          = 0xF; // controller hasn't filled it

} // namespace ufs
