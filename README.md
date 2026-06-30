# Storage Systems Roadmap — 4-Stage Project Implementation

This repository implements the four-stage learning roadmap described in
[projects-guide.md](projects-guide.md). Each stage peels back one more layer of
storage abstraction, from a pure user-space simulation down to firmware that
runs before the operating system exists.

Every stage lives in its own folder with **heavily commented, educational code**
and a dedicated `README.md` explaining the concepts, how to build it, and what
to expect when you run it.

| Stage | Folder | Language | Environment | Core focus |
| --- | --- | --- | --- | --- |
| **1. Simulation** | [stage1-userspace-simulation/](stage1-userspace-simulation/README.md) | C++20 | User space | Block I/O, async queues, Flash Translation Layer & wear leveling |
| **2. Kernel Driver** | [stage2-kernel-driver/](stage2-kernel-driver/README.md) | C | Linux kernel (blk-mq) | Kernel memory, request queues, the OS block stack, `ioctl` |
| **3. Protocol** | [stage3-nvme-protocol/](stage3-nvme-protocol/README.md) | C++17 | Emulation | NVMe registers, doorbells, SQ/CQ, phase tag, DMA |
| **4. Firmware** | [stage4-uefi-driver/](stage4-uefi-driver/README.md) | C | EDK II / UEFI | DXE drivers, handle/protocol model, `EFI_BLOCK_IO_PROTOCOL`, boot-time init |

## The through-line

The same idea — "a RAM region presented as an addressable block device" —
appears at every layer, letting you focus on *the abstraction that changes* at
each step:

```
Stage 1  user-space C++:    app  -> IoScheduler -> FTL -> VirtualBlockDevice (RAM)
                                     (threads/futures)   (wear leveling)

Stage 2  Linux kernel C:    app  -> VFS -> block layer (blk-mq) -> ramblock.ko (vmalloc RAM)
                                                                   /dev/ramblock0

Stage 3  NVMe emulation:    driver -> MMIO regs + doorbells -> [DMA] -> NvmeController (RAM media)
                                       SQ/CQ in shared host memory

Stage 4  UEFI firmware C:   firmware -> EFI_BLOCK_IO_PROTOCOL -> RamBlockIoDxe (pre-boot RAM)
                                        (handle/protocol model)  boot sector @ LBA 0
```

## Suggested order

Work through the stages in order — each README ends with a "Where this leads"
pointer to the next. Stages 1 and 3 build and run on any Linux host with a
modern C/C++ compiler. Stages 2 and 4 are best run inside a **QEMU** virtual
machine (kernel modules and firmware can crash a real machine), and each
stage's README includes the relevant QEMU instructions.

## Quick start (Stages 1 & 3, self-contained)

```bash
# Stage 1 — user-space storage simulation
cd stage1-userspace-simulation
g++ -std=c++20 -Iinclude src/*.cpp -o storage_sim -pthread && ./storage_sim

# Stage 3 — emulated NVMe controller
cd ../stage3-nvme-protocol
g++ -std=c++17 -Iinclude src/*.cpp -o nvme_emu -pthread && ./nvme_emu
```

See each folder's `README.md` for full build/run details, expected output, and
the QEMU workflow for Stages 2 and 4.
