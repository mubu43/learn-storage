# Stage 3 — Emulated NVMe Controller (Low-Level Protocol & DMA)

> **Goal:** Master the mechanics of the NVMe protocol — registers, doorbells,
> submission/completion queues, the phase tag, and DMA — by building a working
> controller emulator and the host driver that drives it.

NVMe has no "bus transaction" API. The driver and controller communicate
**entirely through shared host memory plus a handful of memory-mapped
registers**:

* The driver writes 64-byte **command** structures into a **Submission Queue
  (SQ)** it allocated in host RAM.
* It "**rings a doorbell**" (an MMIO register write) to tell the controller the
  queue tail moved.
* The controller **DMA-reads** the command out of host memory, executes it,
  **DMA-transfers** data to/from the buffers named by the command's **PRP**
  (Physical Region Page) pointers, and writes a 16-byte **completion** into the
  **Completion Queue (CQ)**.
* The driver detects the new completion by polling its **phase tag** bit.

This project models all of that against a simulated address space.

---

## Components

| File | Role |
| --- | --- |
| [include/nvme_spec.hpp](stage3-nvme-protocol/include/nvme_spec.hpp) | Exact on-the-wire layouts: 64-byte SQE, 16-byte CQE, register offsets, opcodes, Identify payload |
| [include/host_memory.hpp](stage3-nvme-protocol/include/host_memory.hpp) | Simulated host physical RAM with `Dma*` (controller) vs `Cpu*` (driver) accessors |
| [include/nvme_controller.hpp](stage3-nvme-protocol/include/nvme_controller.hpp) / [src/nvme_controller.cpp](stage3-nvme-protocol/src/nvme_controller.cpp) | The "hardware": register file, doorbells, a polling controller thread, command execution |
| [src/main.cpp](stage3-nvme-protocol/src/main.cpp) | The "driver": initializes the controller and submits Identify / Write / Read |

### Why a separate controller thread?
Real hardware runs concurrently with the CPU. The controller thread continuously
polls the submission doorbell; when the driver rings it, the controller wakes,
fetches and processes commands, and posts completions — all without the driver
calling any controller function directly. The two sides only ever share
**memory and register values**, exactly like real NVMe over PCIe.

### The initialization handshake (in `main.cpp`)
1. Read `CAP` to learn the max queue depth.
2. Allocate the Admin SQ/CQ in host memory.
3. Program `AQA` (queue sizes), `ASQ`/`ACQ` (queue base addresses).
4. Set `CC.EN = 1` to enable the controller, then spin until `CSTS.RDY = 1`.

### The command loop
For each command the driver:
1. Writes the SQE into the next SQ slot.
2. Advances its tail and **rings the submission doorbell**.
3. Polls the CQ entry, watching the **phase tag** flip to know it's new.
4. Advances its CQ head and rings the **completion doorbell**.

---

## What you learn
The actual NVMe specification mechanics: how doorbells signal queue movement,
how command descriptors (SQE) and completions (CQE) are laid out, how PRP
pointers describe DMA buffers, how the phase tag enables interrupt-free
completion detection, and how a controller services queue pairs concurrently.

---

## Build & run

Requires a C++17 compiler.

### CMake
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/nvme_emu
```

### Single command
```bash
g++ -std=c++17 -Wall -Wextra -Iinclude src/*.cpp -o nvme_emu -pthread
./nvme_emu
```

### Expected output (abridged)
```
=== Stage 3: Emulated NVMe Controller ===
[init] CAP register = 0x3ff (MQES+1 = 1024 entries)
[init] Admin SQ @ 0x..., Admin CQ @ 0x...
[init] CSTS.RDY observed -> controller is ready
[A] Identify Controller (opcode 0x06, CNS=1)
    status = SUCCESS
    model  = "Emulated NVMe Controller (Stage 3)            "
[B] Write 1 block to LBA 100 (opcode 0x01)   status = SUCCESS
[C] Read it back ...   DMA round-trip integrity: OK (read matches write)
[D] Read past end of device ...   status = LBA_OUT_OF_RANGE
=== All NVMe demos finished successfully ===
```

---

## Relationship to real QEMU
The project guide also mentions extending QEMU's NVMe device. The concepts map
directly: QEMU's `hw/nvme/ctrl.c` implements the same register file, doorbell
handlers (`nvme_process_db`), SQE fetch via DMA, and CQE posting. This
standalone emulator isolates those ideas so they're easy to study before diving
into QEMU's larger codebase.

## Files
```
stage3-nvme-protocol/
├── include/
│   ├── nvme_spec.hpp        # protocol structures, opcodes, registers
│   ├── host_memory.hpp      # simulated host RAM + DMA
│   └── nvme_controller.hpp  # the emulated controller
├── src/
│   ├── nvme_controller.cpp
│   └── main.cpp             # the host-side NVMe driver demo
├── CMakeLists.txt
└── README.md
```

## Where this leads
**Stage 4** moves below the OS entirely: a UEFI DXE driver that discovers a
storage device like this one *before any operating system exists* and reads a
boot sector from it.
