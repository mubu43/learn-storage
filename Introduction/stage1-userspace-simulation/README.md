# Stage 1 — User-Space Storage Simulation (Software Layer)

> **Goal:** Learn storage protocols and block-level I/O semantics in plain
> user-space C++, with no hardware and no kernel panics.

This stage builds a **virtual storage stack entirely in user space**. It models
the three layers every real SSD/eMMC/UFS device has, from the bottom up:

| Layer | Class | Responsibility |
| --- | --- | --- |
| Physical medium | `VirtualBlockDevice` | Fixed-size block storage (RAM or file) |
| Flash management | `FlashTranslationLayer` (FTL) | Wear leveling, erase-before-write, out-of-place updates, garbage collection |
| Request path | `IoScheduler` | Synchronous **and** asynchronous I/O queues driven by worker threads |

---

## 1. The block device (`block_device.hpp/.cpp`)

Real disks cannot read or write a single byte — the smallest unit of transfer
is a **block** (a.k.a. sector), traditionally 512 bytes and increasingly 4096
("4K-native"). `VirtualBlockDevice`:

* Stores data either in a `std::vector<uint8_t>` (RAM disk) or in a raw binary
  file (persistent backing store).
* Exposes only `ReadBlock(lba, …)` / `WriteBlock(lba, …)` — strict block-level
  access.
* Translates a **Logical Block Address (LBA)** into a byte offset and
  bounds-checks every access, exactly like a real device returning
  "LBA out of range".

## 2. The Flash Translation Layer (`ftl.hpp/.cpp`)

NAND flash has two physical quirks a plain block device does not:

1. **Erase-before-write** — you cannot overwrite a page in place; the whole
   erase-block must be erased first.
2. **Limited endurance** — each physical block survives only a finite number of
   program/erase (P/E) cycles.

The FTL hides both behind a clean, overwritable LBA interface using:

* **Logical→Physical (L2P) mapping** so a logical address can move around.
* **Out-of-place writes** — every write lands on a *fresh* physical block; the
  old one is marked stale.
* **Wear leveling** — `AllocateFreeBlock()` always picks the *least-erased*
  free block, spreading wear evenly (try Demo C, which rewrites one LBA 1000×).
* **Garbage collection** — stale blocks are reclaimed and their erase counter
  bumped when free space runs low.
* **Over-provisioning** — it exposes fewer logical blocks than exist physically;
  the hidden spare capacity is what makes out-of-place writes and GC possible.

## 3. The I/O scheduler (`io_queue.hpp/.cpp`)

Applications never poke the device directly. Requests go onto a **queue** that
worker threads service — the user-space analogue of the kernel block layer and
of the NVMe submission/completion queues you build in Stage 3.

* Thread-safe queue guarded by `std::mutex` + `std::condition_variable`.
* Worker threads use C++20 `std::jthread` + `std::stop_token` for clean shutdown.
* **Async API** (`SubmitRead`/`SubmitWrite`) returns a `std::future<IoResult>`.
* **Sync API** (`Read`/`Write`) is just `Submit…().get()` — proving sync and
  async share one mechanism.

---

## What you learn

Block-level I/O, sector/LBA addressing, asynchronous I/O queuing with real
threading primitives, and the software logic behind flash storage management
(FTL, wear leveling, GC, over-provisioning).

---

## Build & run

Requires a **C++20** compiler (GCC 11+, Clang 14+) because of `std::jthread`.

### Option A — CMake
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/storage_sim
```

### Option B — single g++ command
```bash
g++ -std=c++20 -Wall -Wextra -Iinclude src/*.cpp -o storage_sim -pthread
./storage_sim
```

### Expected output (abridged)
```
=== Stage 1: User-Space Storage Simulation ===
[1] VirtualBlockDevice: 256 blocks x 4096 B = 1048576 bytes (RAM-backed)
[2] FlashTranslationLayer exposes 192 logical blocks ...
[3] IoScheduler started with worker threads
[A] Synchronous write+read of LBA 10...  data integrity: OK
[B] Asynchronously submitting 32 writes at once... completed 32/32
[C] Rewriting LBA 5 one thousand times (wear-leveling test)
    FTL stats: writes=... erases=... wear[min=.., max=..]
[D] Reading never-written LBA 200...  OK (reads back as zeros)
=== All demos finished successfully ===
```

## Files
```
stage1-userspace-simulation/
├── include/
│   ├── block_device.hpp   # raw block storage interface
│   ├── ftl.hpp            # flash translation layer
│   └── io_queue.hpp       # async/sync request scheduler
├── src/
│   ├── block_device.cpp
│   ├── ftl.cpp
│   ├── io_queue.cpp
│   └── main.cpp           # layered demonstration / self-test
├── CMakeLists.txt
└── README.md
```

## Where this leads
In **Stage 2** the same RAM-disk concept moves *into the Linux kernel* as a real
block device driver, so the OS itself can mount and use it.
