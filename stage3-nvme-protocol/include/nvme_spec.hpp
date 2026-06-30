// =============================================================================
//  nvme_spec.hpp  -  NVMe data structures, opcodes and register layout
// -----------------------------------------------------------------------------
//  Stage 3 - Low-Level Protocols & Hardware Emulation
//
//  This header captures the *on-the-wire* shapes that the NVMe specification
//  defines. Real NVMe hardware and drivers agree on these exact byte layouts
//  because they communicate purely through shared memory: the driver writes
//  command structures into host RAM, and the controller reads them back via
//  DMA. Getting the field offsets right is the whole game.
//
//  References: NVMe Base Specification — Submission Queue Entry (64 bytes),
//  Completion Queue Entry (16 bytes), Controller Register map, and the
//  Identify / Read / Write commands.
// =============================================================================
#pragma once

#include <array>
#include <cstdint>

namespace nvme {

// ---- Fundamental sizes ------------------------------------------------------
inline constexpr std::uint32_t kSqEntrySize = 64;  // Submission entry bytes.
inline constexpr std::uint32_t kCqEntrySize = 16;  // Completion entry bytes.
inline constexpr std::uint32_t kPageSize    = 4096;
inline constexpr std::uint32_t kLbaSize     = 512;  // logical block size.

// ---- Controller register offsets within the BAR (MMIO space) ---------------
//  These are byte offsets the driver writes to in order to configure the
//  controller. In real hardware this BAR is a PCIe memory-mapped region.
enum Register : std::uint32_t {
    kRegCAP   = 0x00,  // Controller Capabilities (RO)         (8 bytes)
    kRegVS    = 0x08,  // Version                              (4 bytes)
    kRegCC    = 0x14,  // Controller Configuration             (4 bytes)
    kRegCSTS  = 0x1C,  // Controller Status                    (4 bytes)
    kRegAQA   = 0x24,  // Admin Queue Attributes               (4 bytes)
    kRegASQ   = 0x28,  // Admin Submission Queue base address  (8 bytes)
    kRegACQ   = 0x30,  // Admin Completion Queue base address  (8 bytes)
    kRegDoorbellBase = 0x1000,  // Submission/Completion doorbells start here.
};

// CC.EN (bit 0) — set by the driver to enable the controller.
inline constexpr std::uint32_t kCC_EN   = 1u << 0;
// CSTS.RDY (bit 0) — set by the controller once it is ready.
inline constexpr std::uint32_t kCSTS_RDY = 1u << 0;

// ---- Opcodes ----------------------------------------------------------------
enum AdminOpcode : std::uint8_t {
    kAdminIdentify = 0x06,
};

enum NvmOpcode : std::uint8_t {
    kNvmWrite = 0x01,
    kNvmRead  = 0x02,
};

// ---- Submission Queue Entry (64 bytes) -------------------------------------
//  A command. The two PRP entries are "Physical Region Page" pointers: the
//  physical (host) addresses of the data buffer the controller should DMA
//  to/from. Command Dword 10/12 carry command-specific parameters (e.g. the
//  starting LBA and the number of blocks for Read/Write).
#pragma pack(push, 1)
struct SubmissionEntry {
    std::uint8_t  opcode;     // CDW0[7:0]   - operation to perform.
    std::uint8_t  flags;      // CDW0[15:8]  - PRP/SGL selector etc.
    std::uint16_t command_id; // CDW0[31:16] - echoed back in the completion.
    std::uint32_t nsid;       // Namespace identifier.
    std::uint64_t reserved2;  // CDW2-3.
    std::uint64_t metadata;   // Metadata pointer (unused here).
    std::uint64_t prp1;       // Data pointer 1 (host physical address).
    std::uint64_t prp2;       // Data pointer 2 (host physical address).
    std::uint32_t cdw10;      // Command-specific (Identify CNS / LBA low).
    std::uint32_t cdw11;      // Command-specific (LBA high).
    std::uint32_t cdw12;      // Command-specific (block count - 1, "NLB").
    std::uint32_t cdw13;
    std::uint32_t cdw14;
    std::uint32_t cdw15;
};
static_assert(sizeof(SubmissionEntry) == kSqEntrySize, "SQE must be 64 bytes");

// ---- Completion Queue Entry (16 bytes) -------------------------------------
//  Posted by the controller when a command finishes. `status` top 15 bits hold
//  the status code; bit 0 is the Phase Tag the driver uses to detect new
//  entries without an interrupt.
struct CompletionEntry {
    std::uint32_t result;      // Command-specific result (DW0).
    std::uint32_t reserved;    // DW1.
    std::uint16_t sq_head;     // Updated SQ head pointer.
    std::uint16_t sq_id;       // Submission queue identifier.
    std::uint16_t command_id;  // Mirrors the command's command_id.
    std::uint16_t status;      // [15:1]=status code, [0]=phase tag.
};
static_assert(sizeof(CompletionEntry) == kCqEntrySize, "CQE must be 16 bytes");

// ---- Identify Controller data structure (subset, 4096 bytes total) ---------
//  Returned by the Identify (CNS=1) command. We populate a handful of the
//  well-known fields so a driver can read a model string back.
struct IdentifyController {
    std::uint16_t vid;             // PCI vendor ID.
    std::uint16_t ssvid;           // Subsystem vendor ID.
    std::array<char, 20> serial;   // Serial number (ASCII, space-padded).
    std::array<char, 40> model;    // Model number (ASCII, space-padded).
    std::array<char, 8>  firmware; // Firmware revision.
    std::array<std::uint8_t, 4096 - 2 - 2 - 20 - 40 - 8> reserved;
};
static_assert(sizeof(IdentifyController) == 4096,
              "Identify Controller payload is one 4KiB page");
#pragma pack(pop)

// Status codes (placed in CompletionEntry.status >> 1).
enum StatusCode : std::uint16_t {
    kStatusSuccess          = 0x00,
    kStatusInvalidOpcode    = 0x01,
    kStatusInvalidField     = 0x02,
    kStatusDataTransferError = 0x04,
    kStatusLbaOutOfRange    = 0x80,
};

}  // namespace nvme
