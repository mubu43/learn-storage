// =============================================================================
//  target.c  -  NVMe/TCP TARGET (the "controller" / storage subsystem)
// -----------------------------------------------------------------------------
//  Project 1 - NVMe-over-Fabrics user-space target / initiator
//
//  This program is a user-space NVMe controller. It owns the *namespace* (a
//  RAM-backed block device) and answers NVMe commands that arrive wrapped in
//  NVMe/TCP PDUs. It is the moral equivalent of an SPDK NVMe-oF target, written
//  from scratch and small enough to read in one sitting.
//
//  KEY ARCHITECTURE IDEAS DEMONSTRATED
//  -----------------------------------
//    * Polling-mode reactor: a single thread drives ALL connections via epoll,
//      the way SPDK uses one "reactor" thread per core with no per-I/O context
//      switches. (We use a blocking read AFTER epoll reports readiness so the
//      framing stays simple; the structure is the lesson.)
//    * Queue pairs == TCP connections: each accepted socket is one NVMe queue.
//      The admin queue (qid 0) is just the first one a host connects.
//    * Command set is transport-agnostic: the very same 64-byte SQE that PCIe
//      NVMe uses is parsed here; only the framing around it is new.
//    * Zero-copy-ish data path: READ payload is sent straight from the
//      namespace buffer; WRITE payload is memcpy'd directly into it. No
//      intermediate user buffers per block.
//
//  Run:   ./nvmeof_target 4420
//  Then:  ./nvmeof_initiator 127.0.0.1 4420
// =============================================================================
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/epoll.h>

#include "nvme.h"
#include "nvme_tcp.h"
#include "net_util.h"

// ---- The storage media: a single RAM-backed namespace ----------------------
#define NS_CAPACITY_MB 64
#define NS_BYTES       ((size_t)NS_CAPACITY_MB * 1024 * 1024)
#define NS_BLOCKS      (NS_BYTES / NVME_LBA_SIZE)

static uint8_t *g_namespace;       // the actual block storage (RAM)
static const char *MODEL  = "UserspaceNVMeoF-Target";
static const char *SERIAL = "SN-0000000000000001";

// ---------------------------------------------------------------------------
//  Build and send a response capsule (CQE) for a finished command.
// ---------------------------------------------------------------------------
static int send_completion(int fd, uint16_t cid, uint16_t sq_id,
                           uint16_t status_code, uint32_t result) {
    NvmeTcpRspPdu rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.ch.pdu_type = NVME_TCP_RSP;
    rsp.ch.hlen     = sizeof(NvmeTcpCommonHdr);
    rsp.ch.pdo      = 0;
    rsp.ch.plen     = sizeof(rsp);
    rsp.cqe.command_id = cid;
    rsp.cqe.sq_id      = sq_id;
    rsp.cqe.result     = result;
    // status_code occupies bits [15:1]; phase tag (bit 0) is unused over TCP.
    rsp.cqe.status     = (uint16_t)(status_code << 1);
    return write_full(fd, &rsp, sizeof(rsp));
}

// ---------------------------------------------------------------------------
//  ADMIN: Identify Controller — return a 4 KiB descriptor via a C2H data PDU.
// ---------------------------------------------------------------------------
static int handle_identify(int fd, const NvmeSqe *sqe) {
    NvmeIdentifyController id;
    memset(&id, 0, sizeof(id));
    id.vid = 0x1234; id.ssvid = 0x1234;
    // ASCII fields are space-padded, NOT null-terminated, per the spec.
    memset(id.model, ' ', sizeof(id.model));
    memset(id.serial, ' ', sizeof(id.serial));
    memset(id.firmware, ' ', sizeof(id.firmware));
    memcpy(id.model, MODEL, strlen(MODEL));
    memcpy(id.serial, SERIAL, strlen(SERIAL));
    memcpy(id.firmware, "1.0", 3);

    // Ship the 4 KiB payload as a single Controller-to-Host data PDU.
    NvmeTcpDataPdu hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.ch.pdu_type = NVME_TCP_C2H_DATA;
    hdr.ch.flags    = NVME_TCP_F_DATA_LAST;
    hdr.ch.hlen     = sizeof(hdr);
    hdr.ch.pdo      = sizeof(hdr);
    hdr.ch.plen     = sizeof(hdr) + sizeof(id);
    hdr.command_id  = sqe->command_id;
    hdr.data_offset = 0;
    hdr.data_length = sizeof(id);
    if (write_full(fd, &hdr, sizeof(hdr)) != 0) return -1;
    if (write_full(fd, &id, sizeof(id)) != 0) return -1;
    return send_completion(fd, sqe->command_id, 0, NVME_SC_SUCCESS, 0);
}

// ---------------------------------------------------------------------------
//  NVM READ: stream `nlb+1` blocks from LBA via a C2H data PDU, then complete.
//  The payload is sent directly from g_namespace — no per-block copy.
// ---------------------------------------------------------------------------
static int handle_read(int fd, const NvmeSqe *sqe) {
    uint64_t slba   = ((uint64_t)sqe->cdw11 << 32) | sqe->cdw10;
    uint32_t blocks = sqe->cdw12 + 1;                 // NLB is 0-based
    if (slba + blocks > NS_BLOCKS)
        return send_completion(fd, sqe->command_id, 0,
                               NVME_SC_LBA_OUT_OF_RANGE, 0);

    uint32_t nbytes = blocks * NVME_LBA_SIZE;
    NvmeTcpDataPdu hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.ch.pdu_type = NVME_TCP_C2H_DATA;
    hdr.ch.flags    = NVME_TCP_F_DATA_LAST;
    hdr.ch.hlen     = sizeof(hdr);
    hdr.ch.pdo      = sizeof(hdr);
    hdr.ch.plen     = sizeof(hdr) + nbytes;
    hdr.command_id  = sqe->command_id;
    hdr.data_length = nbytes;
    if (write_full(fd, &hdr, sizeof(hdr)) != 0) return -1;
    if (write_full(fd, g_namespace + slba * NVME_LBA_SIZE, nbytes) != 0)
        return -1;
    return send_completion(fd, sqe->command_id, 0, NVME_SC_SUCCESS, 0);
}

// ---------------------------------------------------------------------------
//  NVM WRITE: pull the H2C data PDU that follows the command, copy it straight
//  into the namespace, then complete.
// ---------------------------------------------------------------------------
static int handle_write(int fd, const NvmeSqe *sqe) {
    uint64_t slba   = ((uint64_t)sqe->cdw11 << 32) | sqe->cdw10;
    uint32_t blocks = sqe->cdw12 + 1;
    if (slba + blocks > NS_BLOCKS)
        return send_completion(fd, sqe->command_id, 0,
                               NVME_SC_LBA_OUT_OF_RANGE, 0);

    // The host now sends an H2C data PDU with the write payload.
    NvmeTcpDataPdu hdr;
    if (read_full(fd, &hdr, sizeof(hdr)) != 0) return -1;
    if (hdr.ch.pdu_type != NVME_TCP_H2C_DATA) return -1;

    uint32_t nbytes = blocks * NVME_LBA_SIZE;
    if (hdr.data_length != nbytes) {
        // Drain whatever the peer sent so the stream stays framed, then fail.
        uint8_t scratch[4096];
        uint32_t left = hdr.data_length;
        while (left) { uint32_t c = left < sizeof(scratch) ? left : sizeof(scratch);
                       if (read_full(fd, scratch, c) != 0) return -1; left -= c; }
        return send_completion(fd, sqe->command_id, 0, NVME_SC_INVALID_FIELD, 0);
    }
    // Receive directly into the namespace backing store.
    if (read_full(fd, g_namespace + slba * NVME_LBA_SIZE, nbytes) != 0)
        return -1;
    return send_completion(fd, sqe->command_id, 0, NVME_SC_SUCCESS, 0);
}

// ---------------------------------------------------------------------------
//  Dispatch one command capsule (already read into `cmd`).
// ---------------------------------------------------------------------------
static int dispatch_command(int fd, const NvmeTcpCmdPdu *cmd) {
    const NvmeSqe *sqe = &cmd->sqe;

    // Fabrics commands share opcode 0x7F; the fctype lives in nsid's low byte.
    if (sqe->opcode == NVME_FABRICS_COMMAND) {
        const NvmeFabricsConnect *con = (const NvmeFabricsConnect *)sqe;
        if (con->fctype == NVME_FCTYPE_CONNECT) {
            printf("[target] CONNECT qid=%u sqsize=%u\n", con->qid, con->sqsize);
            // result DW0 returns the controller ID (we use a fixed 1).
            return send_completion(fd, sqe->command_id, con->qid,
                                   NVME_SC_SUCCESS, 1);
        }
        return send_completion(fd, sqe->command_id, 0, NVME_SC_INVALID_FIELD, 0);
    }

    switch (sqe->opcode) {
    case NVME_ADMIN_IDENTIFY:     return handle_identify(fd, sqe);
    case NVME_ADMIN_SET_FEATURES: return send_completion(fd, sqe->command_id,
                                                         0, NVME_SC_SUCCESS, 0);
    case NVME_NVM_READ:           return handle_read(fd, sqe);
    case NVME_NVM_WRITE:          return handle_write(fd, sqe);
    case NVME_NVM_FLUSH:          return send_completion(fd, sqe->command_id,
                                                         0, NVME_SC_SUCCESS, 0);
    default:
        printf("[target] unknown opcode 0x%02x\n", sqe->opcode);
        return send_completion(fd, sqe->command_id, 0,
                               NVME_SC_INVALID_OPCODE, 0);
    }
}

// ---------------------------------------------------------------------------
//  Service one ready connection: read the 8-byte common header, learn the PDU
//  type, then read the rest and handle it. Returns -1 if the connection died.
// ---------------------------------------------------------------------------
static int service_connection(int fd) {
    NvmeTcpCommonHdr ch;
    if (read_full(fd, &ch, sizeof(ch)) != 0) return -1;  // peer closed

    switch (ch.pdu_type) {
    case NVME_TCP_ICREQ: {
        // Read the remainder of the ICReq, then answer with an ICResp.
        NvmeTcpIcReq req; req.ch = ch;
        if (read_full(fd, (uint8_t *)&req + sizeof(ch),
                      ch.plen - sizeof(ch)) != 0) return -1;
        NvmeTcpIcResp resp; memset(&resp, 0, sizeof(resp));
        resp.ch.pdu_type = NVME_TCP_ICRESP;
        resp.ch.hlen = sizeof(resp);
        resp.ch.plen = sizeof(resp);
        resp.cpda = 0;            // no extra alignment
        resp.maxdata = 1u << 20;  // 1 MiB max per data PDU
        printf("[target] connection initialized (ICReq/ICResp)\n");
        return write_full(fd, &resp, sizeof(resp));
    }
    case NVME_TCP_CMD: {
        NvmeTcpCmdPdu cmd; cmd.ch = ch;
        if (read_full(fd, (uint8_t *)&cmd + sizeof(ch),
                      sizeof(cmd) - sizeof(ch)) != 0) return -1;
        return dispatch_command(fd, &cmd);
    }
    default:
        printf("[target] unexpected PDU type 0x%02x\n", ch.pdu_type);
        return -1;
    }
}

int main(int argc, char **argv) {
    int port = (argc > 1) ? atoi(argv[1]) : 4420;

    g_namespace = calloc(1, NS_BYTES);
    if (!g_namespace) { perror("calloc"); return 1; }
    printf("[target] namespace: %d MiB, %zu blocks of %d bytes\n",
           NS_CAPACITY_MB, NS_BLOCKS, NVME_LBA_SIZE);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind"); return 1;
    }
    listen(lfd, 16);
    printf("[target] listening on port %d (Ctrl-C to stop)\n", port);

    // ---- The polling-mode reactor ------------------------------------------
    //  One epoll instance multiplexes the listener + every queue-pair socket.
    //  A real SPDK reactor would busy-poll with timeout 0 and pin to a core;
    //  we use a blocking wait to be a good citizen on a shared dev box, but the
    //  single-thread, no-per-I/O-thread structure is identical.
    int ep = epoll_create1(0);
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = lfd };
    epoll_ctl(ep, EPOLL_CTL_ADD, lfd, &ev);

    struct epoll_event events[64];
    for (;;) {
        int n = epoll_wait(ep, events, 64, -1);
        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;
            if (fd == lfd) {
                int cfd = accept(lfd, NULL, NULL);
                if (cfd < 0) continue;
                setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                struct epoll_event cev = { .events = EPOLLIN, .data.fd = cfd };
                epoll_ctl(ep, EPOLL_CTL_ADD, cfd, &cev);
                printf("[target] new queue pair (fd=%d)\n", cfd);
            } else {
                if (service_connection(fd) != 0) {
                    printf("[target] queue pair closed (fd=%d)\n", fd);
                    epoll_ctl(ep, EPOLL_CTL_DEL, fd, NULL);
                    close(fd);
                }
            }
        }
    }
    free(g_namespace);
    return 0;
}
