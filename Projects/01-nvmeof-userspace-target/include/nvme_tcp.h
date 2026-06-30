// =============================================================================
//  nvme_tcp.h  -  NVMe/TCP transport PDU framing
// -----------------------------------------------------------------------------
//  Project 1 - NVMe-over-Fabrics user-space target / initiator
//
//  NVMe/TCP carries NVMe commands inside "PDUs" (Protocol Data Units) on a plain
//  TCP byte stream. Every PDU starts with the same 8-byte *common header* (CH)
//  that says what kind of PDU it is and how long it is, so the receiver can
//  frame the stream deterministically. The CH is the only thing the transport
//  layer needs to understand; everything after it is NVMe command-set payload.
//
//  PDU types used in this project:
//    ICReq / ICResp  - "initialize connection": negotiate PDU data alignment.
//    CapsuleCmd      - carries a 64-byte SQE (+ optional in-capsule data).
//    CapsuleResp     - carries a 16-byte CQE.
//    H2CData         - host -> controller bulk data (e.g. payload of a WRITE).
//    C2HData         - controller -> host bulk data (e.g. payload of a READ).
//
//  Reference: NVMe/TCP Transport Specification 1.0a.
// =============================================================================
#ifndef NVMEOF_NVME_TCP_H
#define NVMEOF_NVME_TCP_H

#include <stdint.h>
#include "nvme.h"

// ---- PDU type codes ---------------------------------------------------------
enum {
    NVME_TCP_ICREQ        = 0x00,  // initialize connection request
    NVME_TCP_ICRESP       = 0x01,  // initialize connection response
    NVME_TCP_CMD          = 0x04,  // command capsule (contains an SQE)
    NVME_TCP_RSP          = 0x05,  // response capsule (contains a CQE)
    NVME_TCP_H2C_DATA     = 0x06,  // host-to-controller data
    NVME_TCP_C2H_DATA     = 0x07,  // controller-to-host data
};

// ---- PDU flags --------------------------------------------------------------
enum {
    NVME_TCP_F_DATA_LAST = (1u << 2),  // last data PDU for this command
};

#pragma pack(push, 1)
// ---- Common Header (8 bytes) -----------------------------------------------
//  Present at the front of EVERY PDU. `plen` is the total PDU length including
//  this header, so a reader does: read 8 bytes -> learn plen -> read the rest.
typedef struct {
    uint8_t  pdu_type;  // one of NVME_TCP_*
    uint8_t  flags;     // NVME_TCP_F_*
    uint8_t  hlen;      // header length (bytes) including this CH
    uint8_t  pdo;       // pdu data offset (where the data blob begins)
    uint32_t plen;      // total PDU length in bytes (header + data)
} NvmeTcpCommonHdr;

// ---- ICReq / ICResp (connection init) --------------------------------------
typedef struct {
    NvmeTcpCommonHdr ch;
    uint16_t pfv;        // PDU format version (0)
    uint8_t  hpda;       // host PDU data alignment (in dwords)
    uint8_t  digest;     // header/data digest enable bits (0 = none)
    uint32_t maxr2t;     // max outstanding R2T (unused in this subset)
    uint8_t  rsvd[112];  // pads the connection-init PDU to 128 bytes
} NvmeTcpIcReq;

typedef struct {
    NvmeTcpCommonHdr ch;
    uint16_t pfv;
    uint8_t  cpda;       // controller PDU data alignment
    uint8_t  digest;
    uint32_t maxdata;    // max data per H2C/C2H PDU the controller accepts
    uint8_t  rsvd[112];
} NvmeTcpIcResp;

// ---- Command capsule: common header + a full 64-byte SQE -------------------
//  If the command carries small data inline (in-capsule), it follows the SQE
//  in the same PDU; large transfers use separate H2C/C2H data PDUs instead.
typedef struct {
    NvmeTcpCommonHdr ch;
    NvmeSqe          sqe;
} NvmeTcpCmdPdu;

// ---- Response capsule: common header + a 16-byte CQE -----------------------
typedef struct {
    NvmeTcpCommonHdr ch;
    NvmeCqe          cqe;
} NvmeTcpRspPdu;

// ---- Data PDU header (H2C or C2H) ------------------------------------------
//  Followed immediately by `data_length` bytes of payload.
typedef struct {
    NvmeTcpCommonHdr ch;
    uint16_t command_id;   // which command this data belongs to
    uint16_t rsvd;
    uint32_t data_offset;  // byte offset within the command's buffer
    uint32_t data_length;  // number of payload bytes in this PDU
    uint32_t rsvd2;
} NvmeTcpDataPdu;
#pragma pack(pop)

#endif  // NVMEOF_NVME_TCP_H
