// =============================================================================
//  nvme.h  -  Core NVMe data structures shared by target and initiator
// -----------------------------------------------------------------------------
//  Project 1 - NVMe-over-Fabrics user-space target / initiator
//
//  NVMe is a *shared-memory* protocol: the host and the controller agree on the
//  exact byte layout of a 64-byte Submission Queue Entry (SQE, "a command") and
//  a 16-byte Completion Queue Entry (CQE, "a response"). Over PCIe those live in
//  host RAM and the controller DMAs them. Over Fabrics (this project) the very
//  same 64/16-byte structures are *wrapped in network PDUs* and shipped over
//  TCP. That reuse is the whole elegance of NVMe-oF: the command set never
//  changes, only the transport that carries it.
//
//  References: NVMe Base Spec 2.0 (SQE/CQE, Identify) and NVMe-oF 1.1
//  (Fabrics commands: Connect, Property Get/Set).
// =============================================================================
#ifndef NVMEOF_NVME_H
#define NVMEOF_NVME_H

#include <stdint.h>
#include <assert.h>

// ---- Fundamental sizes ------------------------------------------------------
enum {
    NVME_SQE_SIZE = 64,    // Submission queue entry (one command).
    NVME_CQE_SIZE = 16,    // Completion queue entry (one response).
    NVME_LBA_SIZE = 512,   // Logical block size of our namespace.
};

// ---- Opcodes ----------------------------------------------------------------
// Admin command set.
enum {
    NVME_ADMIN_IDENTIFY     = 0x06,
    NVME_ADMIN_SET_FEATURES = 0x09,
    NVME_ADMIN_GET_FEATURES = 0x0A,
};

// NVM (I/O) command set.
enum {
    NVME_NVM_FLUSH = 0x00,
    NVME_NVM_WRITE = 0x01,
    NVME_NVM_READ  = 0x02,
};

// Fabrics command set. These ride in the SAME 64-byte SQE but with opcode 0x7F;
// the `fctype` byte (cdw0 byte 4, here `nsid` low byte in the fabrics layout)
// selects the specific fabrics operation.
enum {
    NVME_FABRICS_COMMAND = 0x7F,
    NVME_FCTYPE_PROP_SET = 0x00,  // write a controller property (register).
    NVME_FCTYPE_CONNECT  = 0x01,  // create/bind a queue to the controller.
    NVME_FCTYPE_PROP_GET = 0x04,  // read a controller property (register).
};

// ---- Submission Queue Entry (64 bytes) -------------------------------------
//  This is the canonical NVM/admin command layout. Fabrics commands overlay a
//  different meaning on the same bytes (see NvmeFabricsConnect below) but the
//  size and the opcode/command_id positions are identical, which is exactly why
//  one queue engine can carry both.
#pragma pack(push, 1)
typedef struct {
    uint8_t  opcode;      // CDW0[7:0]
    uint8_t  flags;       // CDW0[15:8]  (PSDT / fused — unused here)
    uint16_t command_id;  // CDW0[31:16] echoed back in the completion
    uint32_t nsid;        // Namespace ID (or fabrics fctype in byte 0)
    uint64_t rsvd2;       // CDW2-3
    uint64_t metadata;    // Metadata pointer (unused)
    uint64_t prp1;        // Data pointer 1 (PCIe) / SGL address 0 (fabrics)
    uint64_t prp2;        // Data pointer 2
    uint32_t cdw10;       // command-specific (LBA low / Identify CNS / feature)
    uint32_t cdw11;       // command-specific (LBA high / feature value)
    uint32_t cdw12;       // command-specific (NLB = block count minus one)
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
} NvmeSqe;
static_assert(sizeof(NvmeSqe) == NVME_SQE_SIZE, "SQE must be 64 bytes");

// ---- Completion Queue Entry (16 bytes) -------------------------------------
//  Posted by the controller when a command finishes. `status` top 15 bits are
//  the status code; bit 0 is the Phase Tag (used over PCIe to detect new
//  completions without an interrupt — the polling-mode trick).
typedef struct {
    uint32_t result;      // DW0 — command-specific result
    uint32_t rsvd;        // DW1
    uint16_t sq_head;     // updated SQ head pointer (flow control)
    uint16_t sq_id;       // submission queue identifier
    uint16_t command_id;  // mirrors the command's command_id
    uint16_t status;      // [15:1] status code, [0] phase tag
} NvmeCqe;
static_assert(sizeof(NvmeCqe) == NVME_CQE_SIZE, "CQE must be 16 bytes");

// ---- Fabrics CONNECT command overlay (64 bytes) ----------------------------
//  Sent first on every queue. It tells the controller "this transport
//  connection IS queue N" and carries the NVMe Qualified Names (NQNs).
typedef struct {
    uint8_t  opcode;      // = NVME_FABRICS_COMMAND (0x7F)
    uint8_t  flags;
    uint16_t command_id;
    uint8_t  fctype;      // = NVME_FCTYPE_CONNECT (0x01)
    uint8_t  rsvd1[19];
    uint16_t recfmt;      // record format (0)
    uint16_t qid;         // queue ID being created (0 = admin)
    uint16_t sqsize;      // submission queue size (entries, 0-based)
    uint8_t  cattr;       // connect attributes
    uint8_t  rsvd2;
    uint32_t kato;        // keep-alive timeout (ms)
    uint8_t  rsvd3[12];
} NvmeFabricsConnect;
static_assert(sizeof(NvmeFabricsConnect) == NVME_SQE_SIZE, "Connect = 64 bytes");
#pragma pack(pop)

// ---- Identify Controller payload (one 4 KiB page, subset populated) --------
#pragma pack(push, 1)
typedef struct {
    uint16_t vid;            // PCI vendor ID
    uint16_t ssvid;          // subsystem vendor ID
    char     serial[20];     // serial number (ASCII, space padded)
    char     model[40];      // model number
    char     firmware[8];    // firmware revision
    uint8_t  reserved[4096 - 2 - 2 - 20 - 40 - 8];
} NvmeIdentifyController;
static_assert(sizeof(NvmeIdentifyController) == 4096, "Identify = 4 KiB");
#pragma pack(pop)

// ---- Status codes (placed in CQE.status >> 1) ------------------------------
enum {
    NVME_SC_SUCCESS           = 0x00,
    NVME_SC_INVALID_OPCODE    = 0x01,
    NVME_SC_INVALID_FIELD     = 0x02,
    NVME_SC_DATA_XFER_ERROR   = 0x04,
    NVME_SC_LBA_OUT_OF_RANGE  = 0x80,
    NVME_SC_CONNECT_INVALID   = 0x82,
};

#endif  // NVMEOF_NVME_H
