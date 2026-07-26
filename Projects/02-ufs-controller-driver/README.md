# Project 2 — Simulated UFS/eMMC Host Controller & Driver Stack

> **Goal:** Build a software-defined **UFS host controller** (the "silicon") and
> the matching **host driver** (the OS side), and have them communicate the way
> real hardware does — through a shared MMIO register file and a shared DMA
> memory arena — never by calling each other's functions. Along the way you
> implement the UFSHCI register model, the UTP transfer-request/doorbell engine,
> UPIU packet framing, and a small SCSI command set.

This is the project from [`../../Projects.md`](../../Projects.md) §1 — *"Simulated
UFS/eMMC Controller & Driver Stack"*. It is written as a self-contained C++17
simulation so it builds and runs anywhere, yet the byte layouts and the
host↔device handshake mirror the JEDEC **UFSHCI (JESD223)** and **UFS**
specifications closely enough to be directly transferable to a real kernel
driver or UEFI storage stack.

---

## 1. What it is

Two objects that model the two sides of a real UFS link:

| Object | Role | Analogue in a real system |
| --- | --- | --- |
| `UfsController` | The **device**: host controller + one Logical Unit (RAM-backed disk). Runs on its own thread. | The UFS controller silicon + the NAND behind it |
| `UfsDriver` | The **host**: turns block requests into descriptors, UPIUs, and doorbell rings. | The Linux `drivers/ufs/` stack or a UEFI storage driver |

They share exactly two things, and communicate through **nothing else**:

1. a block of **MMIO registers** (`UfsHciRegisters`) — the doorbells and status,
2. a flat **host-memory arena** (`HostMemory`) — where descriptors, UPIUs, and
   data buffers live, addressed by byte offset (the model's "physical address").

That strict boundary is the whole point: everything the driver does is something
a real driver also does, and everything the controller does is something real
silicon also does.

---

## 2. Architecture

```
        ┌───────────────────────────┐                         ┌───────────────────────────┐
        │       UfsDriver (host)     │      shared MMIO        │   UfsController (device)   │
        │                            │   ┌─────────────────┐   │      [worker thread]       │
        │  read()/write()/inquiry()  │   │ UfsHciRegisters │   │            │               │
        │            │               │──▶│  HCE  UTRLDBR   │◀──│         step()             │
        │   build CDB + Command UPIU │   │  HCS  IS  UICCMD│   │            │               │
        │            │               │   └─────────────────┘   │   service_uic_command()    │
        │   fill UTRD descriptor     │                         │   scan doorbell bits       │
        │            │               │   ┌─────────────────┐   │            │               │
        │   ring doorbell (UTRLDBR)  │──▶│  HostMemory     │◀──│  process_transfer_slot()   │
        │            │               │   │  UTRD[]  UPIUs  │   │            │               │
        │   poll IS.UTRCS + OCS      │◀──│  data buffers   │──▶│   execute_scsi()           │
        │   read Response UPIU/data  │   └─────────────────┘   │   RAM backing store (LU 0) │
        └───────────────────────────┘                         └───────────────────────────┘
```

### Modules

| File | Responsibility |
| --- | --- |
| [include/ufshci.hpp](include/ufshci.hpp) | The **hardware contract**: the MMIO register file (`UfsHciRegisters`), the register bit definitions (HCE/HCS/IS/doorbells), and the `UtpTransferReqDesc` descriptor. Transport of *control*. |
| [include/upiu.hpp](include/upiu.hpp) | The **packet framing**: the 12-byte UPIU basic header and the Command/Response UPIUs, plus the minimal SCSI opcode/status set. Transport of *commands*. |
| [include/host_memory.hpp](include/host_memory.hpp) | The shared **DMA arena**: a flat byte buffer with a bump allocator and typed views. "Physical addresses" are offsets into it. |
| [include/ufs_controller.hpp](include/ufs_controller.hpp) / [src/ufs_controller.cpp](src/ufs_controller.cpp) | The **device**: UIC link bring-up, doorbell scanning, and the SCSI interpreter (INQUIRY, READ CAPACITY, READ(10), WRITE(10)). |
| [include/ufs_driver.hpp](include/ufs_driver.hpp) / [src/ufs_driver.cpp](src/ufs_driver.cpp) | The **host**: controller enable, `DME_LINKSTARTUP`, slot allocation, CDB/UPIU construction, doorbell ring, completion polling. |
| [src/main.cpp](src/main.cpp) | End-to-end demo: bring-up → enumerate → WRITE → READ → verify. |

---

## 3. Where UFS sits in the stack

UFS is *SCSI carried over a UFS-specific transport*. Reading top to bottom:

```
Filesystem / block layer          "read 8 blocks at LBA 100"
SCSI command set (SBC/SPC)        READ(10) CDB  ─┐
UFS Transport Protocol (UTP)      Command UPIU   │  this project
UFSHCI (register/doorbell model)  UTRD + doorbell│  models all of
UniPro (network/transport)        (abstracted)   │  these layers
M-PHY (physical lanes)            (byte pipe)    ─┘
```

The two things people most often conflate are **UFSHCI** (the *register*
interface the CPU pokes — doorbells, base addresses, status) and **UPIU** (the
*packets* that flow through the memory those registers point at). This project
keeps them in separate headers on purpose so the distinction stays crisp.

---

## 4. How it works end-to-end

A full session, from power-on to verified data:

1. **Controller enable (`HCE`).** The driver writes `HCE.ENABLE=1` and spins
   until the controller reports `HCS.DP` (device present) and `HCS.UCRDY` (UIC
   ready). This models releasing the controller from reset.
2. **Link bring-up (`DME_LINKSTARTUP`).** The driver issues a UIC command through
   the `UICCMD`/`UCMDARG*` registers. The controller sets its internal link-up
   flag and raises `IS.UCCS`. On real hardware this is where UniPro negotiates
   PHY speed, lane count, and power mode. **No transfer command will run before
   this succeeds.**
3. **Transfer list setup.** The driver allocates the `UtpTransferReqDesc` array
   in the shared arena, publishes its address in `UTRLBA`, allocates per-slot
   UPIU scratch, then sets `UTRLRSR.RUN` and waits for `HCS.UTRLRDY`.
4. **Enumerate.** The driver issues `INQUIRY` (vendor/product) and
   `READ CAPACITY(10)` (last LBA + block size) — the same discovery a real OS
   does before it will touch a disk.
5. **WRITE(10).** The driver stages the payload in an arena buffer, builds a
   WRITE CDB inside a Command UPIU, fills a UTRD pointing at the command,
   response, and data buffer, and **rings the doorbell** (`UTRLDBR` bit). The
   controller's worker notices the bit, copies the buffer into the LU backing
   store ("DMA write"), writes OCS + Response UPIU, clears the doorbell bit, and
   raises `IS.UTRCS`.
6. **READ(10).** Same handshake in reverse — the controller copies from the
   backing store into the arena data buffer ("DMA read") and completes.
7. **Verify.** The demo `memcmp`s the read-back against what it wrote and prints
   `SUCCESS: data round-trip verified`.

### The command/completion lifecycle (sequence)

```mermaid
sequenceDiagram
    participant D as UfsDriver (host)
    participant R as MMIO registers
    participant M as HostMemory (DMA)
    participant C as UfsController (device)
    D->>R: HCE.ENABLE = 1
    C-->>R: HCS.DP | HCS.UCRDY
    D->>R: UICCMD = DME_LINKSTARTUP
    C-->>R: IS.UCCS (link up)
    D->>M: write UTRD[slot] + Command UPIU (WRITE CDB) + data
    D->>R: UTRLDBR |= (1<<slot)   (ring doorbell)
    C->>M: read UTRD + CDB, copy data -> backing store
    C->>M: write Response UPIU + OCS
    C-->>R: clear UTRLDBR bit, set IS.UTRCS
    D->>M: read OCS -> success
```

---

## 5. Important design decisions

These are the decisions that make this a faithful UFS model and not just "a
class that stores bytes":

* **Communicate only through registers + shared memory.** The driver never calls
  a `UfsController` method and the controller never calls a `UfsDriver` method.
  The only currency is register writes and bytes at offsets. This is the single
  most important property — it is what forces every step to be something real
  hardware could actually do, and it is why the two halves could be split into
  two processes (or a kernel driver + QEMU device) with no logic change.
* **The controller runs on its own thread.** Real controllers are autonomous DMA
  engines that act *concurrently* with the CPU. Modelling that with a worker
  thread (rather than a synchronous `handle()` call) means the driver genuinely
  has to **ring a doorbell and wait for a completion flag**, exposing the real
  producer/consumer race on `UTRLDBR`/`IS` instead of hiding it.
* **Descriptors reference payloads; they don't contain them.** A `UtpTransferReqDesc`
  is small and fixed-size and holds *offsets* to the Command UPIU, Response UPIU,
  and data buffer. This is the universal hardware pattern (also seen in NVMe PRPs,
  AHCI command tables, xHCI TRBs): tiny descriptors in a ring, variable payloads
  elsewhere. It is what lets one 32-bit doorbell register drive 32 independent
  commands.
* **Doorbell is one bit per slot.** `UTRLDBR` has 32 bits for 32 slots, so slot
  allocation is "find a clear bit", submission is "set the bit", and completion
  is "controller clears the bit". This maps 1:1 to `NUTRS` on real silicon and
  makes the queue depth tangible.
* **Ordering: data before flag, always.** On completion the controller writes the
  OCS and Response UPIU **first**, then clears the doorbell bit and raises
  `IS.UTRCS`. The driver waits on *both* "bit cleared" **and** "OCS is no longer
  the `INVALID_OCS` sentinel" to avoid a torn read where it sees "done" before the
  results have landed. Getting this store/flag ordering right is the essence of
  lock-free hardware/driver interaction.
* **UPIU is byte-packed and big-endian.** All UPIU structs use `#pragma pack(1)`
  and multi-byte fields are byte-swapped to big-endian, exactly as they travel on
  a real UFS link. `static_assert(sizeof(UpiuHeader) == 12)` catches packing
  mistakes at compile time.
* **SCSI, not a bespoke command set.** The commands are real SCSI opcodes
  (INQUIRY `0x12`, READ CAPACITY `0x25`, READ(10) `0x28`, WRITE(10) `0x2A`) with
  real CDB layouts, because that knowledge transfers directly to SAS, SATA (via
  ATA translation), and USB-attached SCSI.

### Security / robustness notes

* Every READ/WRITE **bounds-checks** `lba + blocks` against the LU capacity before
  copying, returning `CHECK CONDITION` with `ILLEGAL REQUEST` sense instead of
  reading or writing out of bounds — the storage-layer version of an OWASP-class
  memory-safety bug.
* `HostMemory::at<T>()` and `bytes()` bounds-check every typed and raw access to
  the arena, so a malformed descriptor offset can't reach outside the simulated
  physical memory.
* Errors are reported **in-band** as SCSI status + OCS, never by crashing or by
  tearing down the link — control-plane framing errors and data-plane command
  errors stay in separate domains.

---

## 6. How the modules interact

```
ufs_driver.cpp     ──includes──▶ ufshci.hpp       (registers, UTRD, doorbell bits)
                   ──includes──▶ upiu.hpp         (build Command UPIU / read Response)
                   ──includes──▶ host_memory.hpp  (alloc descriptors/UPIUs/buffers)

ufs_controller.cpp ──includes──▶ ufshci.hpp       (read doorbell, write OCS/IS)
                   ──includes──▶ upiu.hpp         (parse CDB / build Response UPIU)
                   ──includes──▶ host_memory.hpp  (DMA-style typed access)
```

* `ufshci.hpp`, `upiu.hpp`, and `host_memory.hpp` are **pure data contracts** —
  layouts and helpers, no policy. They are what let the two halves interoperate.
* Inside the controller, `step()` is the *transport/HCI* layer (doorbell scan,
  interrupt status) while `execute_scsi()` is the *command* layer (acts on a CDB).
  This is the same split as "UFSHCI transport driver" vs "SCSI core" in a real
  kernel.
* Inside the driver, `issue_uic()`/`submit_scsi()` are the *transport* primitives;
  `read()`/`write()`/`inquiry()` are the *block/discovery* API layered on top.

---

## 7. Build & run

Requires a C++17 compiler and pthreads (the controller runs on a `std::thread`).

```bash
cd 02-ufs-controller-driver
cmake -S . -B build
cmake --build build
./build/ufs_demo
```

Expected output:

```
[host] bringing up UFS host controller...
[host] link up, transfer list running.
[host] INQUIRY: vendor='SIMUFS  ' product='RAM LU 0        '
[host] READ CAPACITY: last_lba=4095 block_size=512 (2048 KiB total)
[host] WRITE 4 blocks @ LBA 100...
[host] READ  4 blocks @ LBA 100...
[host] SUCCESS: data round-trip verified (2048 bytes).
[host] controller stopped. done.
```

> Not compiled in this environment (bare WSL). The commands above are the exact
> toolchain steps.

### Optional: turning this into a real Linux driver

The model maps onto the real thing almost one-to-one:

* `UfsHciRegisters` → a `struct` overlaid on the controller's MMIO BAR via
  `ioremap()`, accessed with `readl()`/`writel()`.
* `HostMemory::alloc()` → `dma_alloc_coherent()` returning a DMA handle you put in
  `UTRLBA`.
* the doorbell poll → a real MSI/MSI-X interrupt handler that reads `IS`.
* `UfsController` → does not exist on real hardware; it *is* the silicon. To test
  a real driver without hardware you'd replace it with a QEMU UFS device model.

---

## 8. Build it from the ground up

If you were starting from a blank folder, this order keeps every layer testable
the moment you finish it:

1. **The hardware contract first (`ufshci.hpp`).** Define the register struct and
   the bit constants. Decide your `NUTRS`/doorbell model now — one bit per slot —
   because it dictates the driver's whole submission path. Nothing else can be
   written until both sides agree on these registers.
2. **The DMA arena (`host_memory.hpp`).** A flat buffer + bump allocator + typed
   views. Get the bounds checks right here; every later "why did it corrupt
   memory" bug is caught at this layer.
3. **The packet framing (`upiu.hpp`).** Add the 12-byte header and the Command/
   Response UPIUs with `#pragma pack(1)` and `static_assert` on sizes. Fix your
   endianness rule (big-endian on the wire) now — it dictates every field access.
4. **The controller skeleton (`ufs_controller.cpp`).** Implement `step()` doing
   only controller-enable + `HCS` reporting, and the UIC command handler. At this
   point you can bring the link up with no transfers yet.
5. **The driver bring-up (`ufs_driver.cpp::initialize()`).** Implement HCE enable,
   `DME_LINKSTARTUP`, and starting the transfer list. Test: does bring-up return
   `true`? That validates the entire register handshake before any I/O.
6. **One command end-to-end: `INQUIRY`.** Add `submit_scsi()` on the host and the
   INQUIRY handler on the device. It has a simple, fixed-size data-in payload, so
   it's the perfect first proof that descriptors, doorbells, and completion all
   work together.
7. **`READ CAPACITY`, then `WRITE(10)`/`READ(10)`.** Now that the plumbing is
   proven, add the data-movement commands and the LBA bounds checks. Finish with
   the write-then-read round-trip test in `main.cpp` as your regression check.
8. **Only then, harden.** Add task management (abort/LUN reset via the UTMRL),
   more sense codes, and multiple LUs. Doing these before step 6 works is how
   people get lost — build the narrowest end-to-end path first, then widen it.

---

## 9. Glossary

| Term | Meaning |
| --- | --- |
| **UFS** | Universal Flash Storage — the JEDEC successor to eMMC, SCSI over UniPro/M-PHY. |
| **UFSHCI** | UFS Host Controller Interface — the register/DMA programming model (JESD223). |
| **UPIU** | UFS Protocol Information Unit — the packet that carries a command/response/data. |
| **UTP** | UFS Transport Protocol — the layer that moves UPIUs between host and device. |
| **UTRD** | UTP Transfer Request Descriptor — the fixed-size descriptor a doorbell slot points to. |
| **Doorbell (UTRLDBR)** | Register where setting bit *N* tells the controller "process slot *N*". |
| **OCS** | Overall Command Status — the descriptor field the controller fills on completion. |
| **CDB** | Command Descriptor Block — the SCSI command bytes (e.g. READ(10)). |
| **LU / LUN** | Logical Unit / its Number — an addressable disk behind the controller. |
| **UIC / DME** | UniPro Interface Control / Device Management Entity — the link-control command interface. |
| **M-PHY / UniPro** | The physical lanes and the network/transport layer beneath UTP. |
