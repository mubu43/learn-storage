// =============================================================================
//  initiator.c  -  NVMe/TCP INITIATOR (the "host" / driver side)
// -----------------------------------------------------------------------------
//  Project 1 - NVMe-over-Fabrics user-space target / initiator
//
//  This program plays the role of an NVMe host driver. It opens a TCP
//  connection to the target, runs the NVMe/TCP connection handshake, issues the
//  Fabrics CONNECT, identifies the controller, then writes a test pattern and
//  reads it back to prove the data path works end-to-end.
//
//  It mirrors what an OS NVMe-oF driver does, minus the kernel plumbing:
//    1. ICReq/ICResp        - bring the transport connection up.
//    2. Fabrics CONNECT      - bind this connection as a queue pair.
//    3. Identify Controller  - learn model/serial.
//    4. WRITE then READ      - exercise the I/O data path and verify integrity.
//
//  Run target first:  ./nvmeof_target 4420
//  Then:              ./nvmeof_initiator 127.0.0.1 4420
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

#include "nvme.h"
#include "nvme_tcp.h"
#include "net_util.h"

static uint16_t g_cid = 1;  // monotonically increasing command identifier

// ---------------------------------------------------------------------------
//  Read a response capsule (CQE) and check its status. Returns status code.
// ---------------------------------------------------------------------------
static int read_completion(int fd, NvmeCqe *out) {
    NvmeTcpRspPdu rsp;
    if (read_full(fd, &rsp, sizeof(rsp)) != 0) { fprintf(stderr, "EOF\n"); exit(1); }
    if (out) *out = rsp.cqe;
    return rsp.cqe.status >> 1;
}

// ---------------------------------------------------------------------------
//  Send a command capsule wrapping the given SQE.
// ---------------------------------------------------------------------------
static void send_command(int fd, const NvmeSqe *sqe) {
    NvmeTcpCmdPdu cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.ch.pdu_type = NVME_TCP_CMD;
    cmd.ch.hlen = sizeof(NvmeTcpCommonHdr);
    cmd.ch.pdo  = sizeof(NvmeTcpCommonHdr);
    cmd.ch.plen = sizeof(cmd);
    cmd.sqe = *sqe;
    if (write_full(fd, &cmd, sizeof(cmd)) != 0) { perror("write"); exit(1); }
}

// ---- Step 1: transport connection init -------------------------------------
static void do_icreq(int fd) {
    NvmeTcpIcReq req; memset(&req, 0, sizeof(req));
    req.ch.pdu_type = NVME_TCP_ICREQ;
    req.ch.hlen = sizeof(req);
    req.ch.plen = sizeof(req);
    req.pfv = 0; req.hpda = 0; req.digest = 0; req.maxr2t = 0;
    write_full(fd, &req, sizeof(req));

    NvmeTcpIcResp resp;
    if (read_full(fd, &resp, sizeof(resp)) != 0 ||
        resp.ch.pdu_type != NVME_TCP_ICRESP) {
        fprintf(stderr, "ICResp failed\n"); exit(1);
    }
    printf("[init ] transport up: maxdata=%u\n", resp.maxdata);
}

// ---- Step 2: Fabrics CONNECT -----------------------------------------------
static void do_connect(int fd, uint16_t qid) {
    NvmeFabricsConnect con; memset(&con, 0, sizeof(con));
    con.opcode = NVME_FABRICS_COMMAND;
    con.fctype = NVME_FCTYPE_CONNECT;
    con.command_id = g_cid++;
    con.qid = qid;
    con.sqsize = 127;  // 128 entries, 0-based
    con.kato = 0;
    send_command(fd, (const NvmeSqe *)&con);

    NvmeCqe cqe;
    int sc = read_completion(fd, &cqe);
    if (sc != NVME_SC_SUCCESS) { fprintf(stderr, "CONNECT failed sc=%d\n", sc); exit(1); }
    printf("[init ] CONNECT qid=%u ok, controller id=%u\n", qid, cqe.result);
}

// ---- Step 3: Identify Controller -------------------------------------------
static void do_identify(int fd) {
    NvmeSqe sqe; memset(&sqe, 0, sizeof(sqe));
    sqe.opcode = NVME_ADMIN_IDENTIFY;
    sqe.command_id = g_cid++;
    sqe.cdw10 = 1;  // CNS = 1 -> Identify Controller
    send_command(fd, &sqe);

    // The target answers with a C2H data PDU (4 KiB) then a completion.
    NvmeTcpDataPdu hdr;
    if (read_full(fd, &hdr, sizeof(hdr)) != 0 ||
        hdr.ch.pdu_type != NVME_TCP_C2H_DATA) {
        fprintf(stderr, "Identify data PDU missing\n"); exit(1);
    }
    NvmeIdentifyController id;
    if (read_full(fd, &id, sizeof(id)) != 0) { fprintf(stderr, "id read\n"); exit(1); }
    read_completion(fd, NULL);

    char model[41] = {0}, serial[21] = {0};
    memcpy(model, id.model, 40);
    memcpy(serial, id.serial, 20);
    printf("[init ] Identify: vid=0x%04x model='%s' serial='%s'\n",
           id.vid, model, serial);
}

// ---- Step 4a: WRITE `blocks` blocks from `buf` at `slba` -------------------
static void do_write(int fd, uint64_t slba, uint32_t blocks, const void *buf) {
    NvmeSqe sqe; memset(&sqe, 0, sizeof(sqe));
    sqe.opcode = NVME_NVM_WRITE;
    sqe.command_id = g_cid++;
    sqe.nsid = 1;
    sqe.cdw10 = (uint32_t)(slba & 0xFFFFFFFF);
    sqe.cdw11 = (uint32_t)(slba >> 32);
    sqe.cdw12 = blocks - 1;  // NLB is 0-based
    send_command(fd, &sqe);

    // Follow the command with an H2C data PDU carrying the payload.
    uint32_t nbytes = blocks * NVME_LBA_SIZE;
    NvmeTcpDataPdu hdr; memset(&hdr, 0, sizeof(hdr));
    hdr.ch.pdu_type = NVME_TCP_H2C_DATA;
    hdr.ch.flags = NVME_TCP_F_DATA_LAST;
    hdr.ch.hlen = sizeof(hdr);
    hdr.ch.pdo = sizeof(hdr);
    hdr.ch.plen = sizeof(hdr) + nbytes;
    hdr.command_id = sqe.command_id;
    hdr.data_length = nbytes;
    write_full(fd, &hdr, sizeof(hdr));
    write_full(fd, buf, nbytes);

    int sc = read_completion(fd, NULL);
    printf("[init ] WRITE  slba=%lu blocks=%u -> %s\n",
           (unsigned long)slba, blocks, sc == 0 ? "OK" : "FAIL");
}

// ---- Step 4b: READ `blocks` blocks at `slba` into `buf` --------------------
static void do_read(int fd, uint64_t slba, uint32_t blocks, void *buf) {
    NvmeSqe sqe; memset(&sqe, 0, sizeof(sqe));
    sqe.opcode = NVME_NVM_READ;
    sqe.command_id = g_cid++;
    sqe.nsid = 1;
    sqe.cdw10 = (uint32_t)(slba & 0xFFFFFFFF);
    sqe.cdw11 = (uint32_t)(slba >> 32);
    sqe.cdw12 = blocks - 1;
    send_command(fd, &sqe);

    // The target replies with a C2H data PDU then a completion.
    NvmeTcpDataPdu hdr;
    if (read_full(fd, &hdr, sizeof(hdr)) != 0 ||
        hdr.ch.pdu_type != NVME_TCP_C2H_DATA) {
        fprintf(stderr, "READ data PDU missing\n"); exit(1);
    }
    read_full(fd, buf, blocks * NVME_LBA_SIZE);
    int sc = read_completion(fd, NULL);
    printf("[init ] READ   slba=%lu blocks=%u -> %s\n",
           (unsigned long)slba, blocks, sc == 0 ? "OK" : "FAIL");
}

int main(int argc, char **argv) {
    const char *host = (argc > 1) ? argv[1] : "127.0.0.1";
    int port = (argc > 2) ? atoi(argv[2]) : 4420;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host, &addr.sin_addr);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("connect"); return 1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    printf("[init ] connected to %s:%d\n", host, port);

    do_icreq(fd);
    do_connect(fd, 0);   // qid 0 = admin queue
    do_identify(fd);

    // ---- Exercise the data path: write a pattern, read it back, verify. ----
    uint8_t wbuf[4 * NVME_LBA_SIZE];
    uint8_t rbuf[4 * NVME_LBA_SIZE];
    for (size_t i = 0; i < sizeof(wbuf); i++) wbuf[i] = (uint8_t)(i * 7 + 3);

    do_write(fd, /*slba=*/100, /*blocks=*/4, wbuf);
    memset(rbuf, 0, sizeof(rbuf));
    do_read(fd, /*slba=*/100, /*blocks=*/4, rbuf);

    if (memcmp(wbuf, rbuf, sizeof(wbuf)) == 0)
        printf("[init ] DATA VERIFIED: read-back matches written pattern.\n");
    else
        printf("[init ] DATA MISMATCH!\n");

    close(fd);
    return 0;
}
