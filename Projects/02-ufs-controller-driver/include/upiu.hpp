// ============================================================================
//  upiu.hpp  --  UFS Protocol Information Unit (UPIU) packet definitions.
//
//  A UPIU is the atomic transaction unit of the UFS Transport Protocol (UTP).
//  Think of it as the "envelope" that carries a SCSI command, a response, or a
//  task-management request between host and device. Every UPIU starts with the
//  same 12-byte Basic Header, then has a type-specific body.
//
//  Layering recap (top -> bottom), so you can place UPIU in context:
//
//      Application / Filesystem
//      SCSI command set            <- the CDB lives inside a Command UPIU
//      UFS Transport Protocol      <- UPIU (this file)
//      UniPro (network/transport)  <- modeled abstractly in src/unipro.cpp
//      M-PHY (physical lanes)      <- modeled as a byte pipe
//
//  In real hardware the controller DMAs these UPIUs out of host memory; in our
//  model the controller reads them out of the shared HostMemory arena. The
//  byte layout here mirrors the JEDEC UFS spec closely enough that the field
//  names will look familiar if you open the standard.
// ============================================================================
#pragma once

#include <cstdint>
#include <array>

namespace ufs {

// ----------------------------------------------------------------------------
//  Transaction Type codes (UPIU "Transaction Type" field, lower 6 bits)
// ----------------------------------------------------------------------------
enum class UpiuType : uint8_t {
    NopOut          = 0x00, // host -> device keep-alive / link probe
    NopIn           = 0x20, // device -> host response to NopOut
    Command         = 0x01, // host -> device: carries a SCSI CDB
    Response        = 0x21, // device -> host: SCSI status + sense
    DataOut         = 0x02, // host -> device WRITE data burst
    DataIn          = 0x22, // device -> host READ data burst
    TaskMgmtReq     = 0x04, // host -> device: abort task, LUN reset, ...
    TaskMgmtResp    = 0x24, // device -> host task-management response
    ReadyToTransfer = 0x31, // device -> host flow control (RTT) for writes
    QueryReq        = 0x16, // host -> device: read/write a device attribute
    QueryResp       = 0x36, // device -> host query response
    Reject          = 0x3F, // device -> host: malformed UPIU rejected
};

// ----------------------------------------------------------------------------
//  Basic UPIU header (12 bytes) -- identical at the front of every UPIU.
// ----------------------------------------------------------------------------
//  #pragma pack(1): UPIUs are byte streams on the wire, so we must forbid the
//  compiler from inserting padding between fields. Every UPIU struct below is
//  packed for the same reason.
#pragma pack(push, 1)
struct UpiuHeader {
    uint8_t  transaction_type; // one of UpiuType
    uint8_t  flags;            // e.g. R/W direction bit, overflow/underflow
    uint8_t  lun;              // Logical Unit Number this UPIU targets
    uint8_t  task_tag;         // identifies the command (matches resp to req)
    uint8_t  iid_cmd_set_type; // initiator id (upper nibble) + cmd set (lower)
    uint8_t  query_tm_function;// query function OR task-mgmt function code
    uint8_t  response;         // device response code (0 = target success)
    uint8_t  status;           // SCSI status byte (0x00 GOOD, 0x02 CHECK COND.)
    uint8_t  ehs_length;       // extra header segment length (DWORDs)
    uint8_t  device_info;      // device-specific information
    uint16_t data_segment_len; // length of trailing data segment (big-endian)
};
#pragma pack(pop)
static_assert(sizeof(UpiuHeader) == 12, "UPIU header must be exactly 12 bytes");

// ----------------------------------------------------------------------------
//  Command UPIU  --  carries a SCSI Command Descriptor Block (CDB).
// ----------------------------------------------------------------------------
//  The driver builds one of these for every READ/WRITE/INQUIRY/etc. The CDB is
//  the same 16-byte structure the SCSI layer uses everywhere, so the storage
//  protocol knowledge here is directly transferable to SAS/SATA/USB-attached
//  SCSI as well.
#pragma pack(push, 1)
struct CommandUpiu {
    UpiuHeader header;
    uint32_t   expected_data_len; // bytes the command will transfer (big-end.)
    uint8_t    cdb[16];           // the SCSI CDB (READ(10), WRITE(10), ...)
};
#pragma pack(pop)

// ----------------------------------------------------------------------------
//  Response UPIU  --  device -> host completion (SCSI status + sense data).
// ----------------------------------------------------------------------------
#pragma pack(push, 1)
struct ResponseUpiu {
    UpiuHeader header;
    uint32_t   residual_count;  // bytes NOT transferred (over/underflow)
    uint16_t   sense_data_len;  // length of trailing sense data
    uint8_t    sense_data[18];  // SCSI fixed-format sense (for CHECK CONDITION)
};
#pragma pack(pop)

// ----------------------------------------------------------------------------
//  Minimal SCSI command set we support.  These opcodes are the first byte of
//  the CDB and are standardized by the SCSI Block Commands (SBC) and Primary
//  Commands (SPC) specs -- the very same ones a real UFS device implements.
// ----------------------------------------------------------------------------
enum class ScsiOpcode : uint8_t {
    TestUnitReady = 0x00,
    RequestSense  = 0x03,
    Inquiry       = 0x12,
    ModeSense6    = 0x1A,
    ReadCapacity10= 0x25,
    Read10        = 0x28,
    Write10       = 0x2A,
    SyncCache10   = 0x35,
    ReportLuns    = 0xA0,
};

// --- SCSI status byte values (UPIU header.status) ---------------------------
constexpr uint8_t SCSI_STATUS_GOOD          = 0x00;
constexpr uint8_t SCSI_STATUS_CHECK_COND    = 0x02;

// --- UPIU header.response values --------------------------------------------
constexpr uint8_t UPIU_RESP_TARGET_SUCCESS  = 0x00;
constexpr uint8_t UPIU_RESP_TARGET_FAILURE  = 0x01;

// --- SCSI sense keys (first thing host inspects on CHECK CONDITION) ----------
constexpr uint8_t SENSE_KEY_NO_SENSE        = 0x00;
constexpr uint8_t SENSE_KEY_ILLEGAL_REQUEST = 0x05;
constexpr uint8_t SENSE_KEY_NOT_READY       = 0x02;

// ----------------------------------------------------------------------------
//  Helper: convert host-endian to big-endian (UFS/SCSI are big-endian on the
//  wire). Provided here so both controller and driver share one definition.
// ----------------------------------------------------------------------------
inline uint16_t to_be16(uint16_t v) {
    return static_cast<uint16_t>((v >> 8) | (v << 8));
}
inline uint32_t to_be32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}
inline uint16_t from_be16(uint16_t v) { return to_be16(v); }
inline uint32_t from_be32(uint32_t v) { return to_be32(v); }

} // namespace ufs
