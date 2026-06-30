# Project 1 — NVMe-over-Fabrics User-Space Target & Initiator (NVMe/TCP)

> **Goal:** Build a lightweight, user-space NVMe controller (*target*) and host
> driver (*initiator*) that speak **NVMe over TCP** — implementing the NVMe
> command parser, the queue-pair model, and a zero-copy-ish data path from
> scratch, the way an SPDK NVMe-oF target does, but small enough to read in one
> sitting.

This is the project from [`../../Projects.md`](../../Projects.md) §1 — *"Custom
NVMe-over-Fabrics Target or Initiator (user-space)"*. It deliberately does **not**
depend on SPDK or DPDK so it builds anywhere; instead it re-creates the same
ideas (polling reactor, shared command structures, zero-copy data path) with the
plain POSIX socket and `epoll` APIs.

---

## 1. What it is

Two programs that talk to each other:

| Program | Role | Analogue in a real system |
| --- | --- | --- |
| `nvmeof_target` | The **controller** / storage subsystem. Owns a 64 MiB RAM namespace and answers NVMe commands. | The SSD / an SPDK NVMe-oF target |
| `nvmeof_initiator` | The **host** / driver. Connects, identifies the controller, writes and reads data. | The Linux `nvme-tcp` host driver |

They communicate over a TCP socket using **NVMe/TCP PDUs** — the wire format
that wraps standard NVMe commands so they can travel over a network instead of a
PCIe bus.

---

## 2. Architecture

```
        ┌──────────────────────────┐         TCP/IP          ┌──────────────────────────┐
        │      INITIATOR (host)    │      (loopback or       │      TARGET (controller) │
        │                          │       real network)     │                          │
        │  build SQE ─┐            │                         │   epoll reactor (1 thread)│
        │             ▼            │   ┌─────────────────┐   │        │                  │
        │   wrap in CommandCapsule │──▶│ NVMe/TCP PDU    │──▶│   service_connection()    │
        │   (8B CH + 64B SQE)      │   │ stream over TCP │   │        │                  │
        │             ▲            │◀──│                 │◀──│   dispatch_command()      │
        │   parse CompletionCapsule│   └─────────────────┘   │        │                  │
        │   (8B CH + 16B CQE)      │                         │   ┌────▼─────────────┐    │
        │   + C2H/H2C data PDUs    │                         │   │ RAM namespace    │    │
        └──────────────────────────┘                         │   │ 64 MiB block store│   │
                                                             │   └──────────────────┘    │
                                                             └──────────────────────────┘
```

### Modules

| File | Responsibility |
| --- | --- |
| [include/nvme.h](include/nvme.h) | The **command set**: 64-byte SQE, 16-byte CQE, Fabrics CONNECT overlay, Identify payload, opcodes, status codes. Transport-independent. |
| [include/nvme_tcp.h](include/nvme_tcp.h) | The **transport framing**: the 8-byte common header (CH) and the PDU types (ICReq/ICResp, command/response capsules, H2C/C2H data). |
| [include/net_util.h](include/net_util.h) | `read_full` / `write_full` — loop until a whole buffer has moved across the byte-stream socket. |
| [src/target.c](src/target.c) | The controller: epoll polling reactor, per-connection PDU handling, command dispatch, RAM namespace. |
| [src/initiator.c](src/initiator.c) | The host: handshake, CONNECT, Identify, and a write/read-back data-integrity test. |

---

## 3. How it works end-to-end

A full session, from connect to verified data:

1. **Transport init (`ICReq` → `ICResp`).** The initiator opens a TCP socket and
   sends an *Initialize Connection Request*. The target replies with an
   *Initialize Connection Response* announcing its max data-PDU size. This is the
   NVMe/TCP equivalent of bringing a PCIe link up.
2. **Fabrics `CONNECT`.** The initiator sends a CONNECT command. Over Fabrics
   there is no PCIe enumeration, so the host explicitly tells the controller
   *"this TCP connection IS queue N"*. `qid 0` is the **admin queue**. The
   controller returns a controller ID in the completion.
3. **`Identify Controller`.** The initiator asks who it is talking to. The target
   builds a 4 KiB Identify payload (model/serial/firmware), ships it in a
   **C2H (controller-to-host) data PDU**, then posts a completion.
4. **`WRITE`.** The initiator sends a WRITE command capsule, immediately followed
   by an **H2C (host-to-controller) data PDU** carrying the block payload. The
   target copies the payload *directly into its namespace buffer* and completes.
5. **`READ`.** The initiator sends a READ command. The target streams the blocks
   *straight from the namespace buffer* in a C2H data PDU, then completes.
6. **Verify.** The initiator memcmp's the read-back against what it wrote and
   prints `DATA VERIFIED`.

### The command/completion lifecycle (sequence)

```mermaid
sequenceDiagram
    participant H as Initiator (host)
    participant T as Target (controller)
    H->>T: ICReq
    T-->>H: ICResp (maxdata)
    H->>T: Capsule(CONNECT qid=0)
    T-->>H: Capsule(CQE: ctrl id)
    H->>T: Capsule(IDENTIFY)
    T-->>H: C2H Data (4 KiB Identify)
    T-->>H: Capsule(CQE)
    H->>T: Capsule(WRITE slba,nlb)
    H->>T: H2C Data (payload)
    T-->>H: Capsule(CQE)
    H->>T: Capsule(READ slba,nlb)
    T-->>H: C2H Data (payload)
    T-->>H: Capsule(CQE)
```

---

## 4. Important design decisions

These are the decisions a reviewer should understand — they are what make this
"NVMe-oF" and not just "a socket that copies bytes":

* **Reuse the exact NVMe command structures.** The 64-byte SQE in
  [include/nvme.h](include/nvme.h) is byte-for-byte the PCIe NVMe layout, with
  `static_assert(sizeof == 64)`. The whole point of NVMe-oF is that *the command
  set is transport-agnostic*: only the framing changes. Fabrics CONNECT is an
  **overlay** on the same 64 bytes (opcode `0x7F`), which is why one queue engine
  carries both admin/NVM and fabrics commands.
* **Polling-mode reactor, not thread-per-connection.** The target multiplexes
  every queue pair on a single `epoll` loop. This mirrors SPDK's *reactor* model:
  one thread per core, no per-I/O context switches, no lock contention. A
  thread-per-connection design would be simpler to write but throws away the
  latency advantage that is NVMe's entire reason to exist.
* **Queue pair == connection.** Over Fabrics there is no BAR or doorbell; a queue
  pair is simply a transport connection. Modelling each TCP socket as one NVMe
  queue keeps the abstraction honest and matches how `nvme-tcp` actually works.
* **Self-framing PDUs.** Every PDU starts with the 8-byte common header carrying
  `plen` (total length). The reader always does *read 8 bytes → learn length →
  read the rest*, so the byte stream stays deterministically framed. This is the
  single most important correctness property of any stream protocol.
* **Zero-copy-ish data path.** READ sends bytes straight from the namespace
  buffer; WRITE receives straight into it. There is no per-block staging buffer.
  On real hardware this is where you would wire up DMA / RDMA memory regions.
* **Status in the CQE, framing in the CH.** Errors (bad LBA, unknown opcode) are
  returned as NVMe status codes inside the completion, *not* by tearing down the
  connection. The transport only tears down on framing/transport failure. Keeping
  these two error domains separate is essential.

### Security / robustness notes

* Every READ/WRITE **bounds-checks** `slba + blocks` against namespace capacity
  before touching memory — the classic way to avoid an out-of-bounds read/write
  (an OWASP-class memory-safety bug at the storage layer).
* A WRITE whose advertised `data_length` doesn't match the command's block count
  is **drained and rejected** rather than trusted, so a malformed peer cannot
  desynchronize the stream.

---

## 5. How the modules interact

```
initiator.c ──includes──▶ nvme.h        (build SQE / parse CQE)
            ──includes──▶ nvme_tcp.h    (wrap SQE in a capsule PDU)
            ──includes──▶ net_util.h    (read_full / write_full)

target.c    ──includes──▶ nvme.h        (parse SQE / build CQE, Identify)
            ──includes──▶ nvme_tcp.h    (frame PDUs)
            ──includes──▶ net_util.h    (reliable stream I/O)
```

* `nvme.h` and `nvme_tcp.h` are **pure data contracts** — no logic, just the
  shared byte layouts both sides agree on. This is what guarantees the two
  independently-compiled programs interoperate.
* `target.c`'s `service_connection()` is the transport layer (reads a CH, decides
  what kind of PDU it is); `dispatch_command()` is the command layer (acts on the
  SQE). Keeping these two functions separate is the same split as
  "transport driver" vs "NVMe core" in a real stack.

---

## 6. Build & run

Requires a C11 compiler and Linux (for `epoll`).

```bash
cd 01-nvmeof-userspace-target
make                       # builds build/nvmeof_target and build/nvmeof_initiator

# Terminal 1 — start the controller
./build/nvmeof_target 4420

# Terminal 2 — run the host
./build/nvmeof_initiator 127.0.0.1 4420
```

Expected initiator output:

```
[init ] connected to 127.0.0.1:4420
[init ] transport up: maxdata=1048576
[init ] CONNECT qid=0 ok, controller id=1
[init ] Identify: vid=0x1234 model='UserspaceNVMeoF-Target' serial='SN-0000000000000001'
[init ] WRITE  slba=100 blocks=4 -> OK
[init ] READ   slba=100 blocks=4 -> OK
[init ] DATA VERIFIED: read-back matches written pattern.
```

> Not compiled in this environment (bare WSL). The commands above are the exact
> toolchain steps.

---

## 7. Build it from the ground up

If you were writing this from a blank folder, this is the order that keeps you
always able to test the layer you just wrote:

1. **The command contract first (`nvme.h`).** Define the SQE/CQE structs and
   `static_assert` their sizes. Nothing works until both sides agree on these
   bytes, and the asserts catch packing mistakes at compile time. Start here even
   before any networking.
2. **The transport framing (`nvme_tcp.h`).** Add the common header and the PDU
   types. Decide your framing rule ("CH carries total length") now — it dictates
   every read loop you write afterward.
3. **Reliable stream I/O (`net_util.h`).** Write `read_full`/`write_full` and
   convince yourself they handle short reads/writes. Every later bug that *isn't*
   a logic bug will be a framing bug, so harden this early.
4. **The connection handshake.** Implement just ICReq/ICResp on both sides and
   get them to print "transport up". This proves your sockets, framing, and
   helpers all work before you touch the command set.
5. **One admin command end-to-end (`Identify`).** Add command-capsule send on the
   initiator and `service_connection` + `dispatch_command` on the target, but
   support *only* Identify at first. Getting one full command + data PDU +
   completion round-trip working is the hardest single step; everything else is a
   variation on it.
6. **Fabrics `CONNECT`.** Now add the CONNECT overlay. It is "just another
   command" once Identify works, which is the lesson — fabrics rides the same
   rails.
7. **The I/O data path (`WRITE`, then `READ`).** Add the namespace buffer and the
   H2C/C2H data PDUs. Do WRITE before READ so you have known data to read back.
8. **The verification harness.** Have the initiator write a pattern and read it
   back with `memcmp`. This single check catches offset, length, and endianness
   bugs across the entire stack.
9. **Replace the accept loop with `epoll`.** Only after a single connection works
   end-to-end, convert the target to the polling reactor so it can hold many
   queue pairs. Doing this last means you debug the protocol with simple blocking
   code and add scalability once correctness is proven.

**Bring-it-together principle:** build *vertically* (one command working through
all layers) before building *horizontally* (many commands, many connections). A
single verified `Identify` round-trip exercises framing, helpers, dispatch, and
completion all at once — far more valuable than half-finished versions of every
feature.

---

## 8. Where to take it next

* **Add NVMe/RDMA** as a second transport behind the same `nvme.h` command set —
  the strongest proof that your command/transport split is clean.
* **Real zero-copy** via `sendfile`/`splice` or registered RDMA memory regions.
* **Multiple namespaces** and the `Identify Namespace` (CNS=0) command.
* **Keep-alive** timers (the `kato` field is already plumbed through CONNECT).
* **Multiple I/O queues** per host, each its own connection, load-balanced across
  reactor threads pinned to cores.
