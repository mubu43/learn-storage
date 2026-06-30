# Portfolio Projects — Storage, Firmware, Bootloader & RTOS

This directory implements the five portfolio projects described in
[../Projects.md](../Projects.md). Where the [`Introduction/`](../Introduction/README.md)
folder is a *learning ramp* (the same RAM-disk idea re-expressed at four
abstraction layers), the projects here are **standalone, résumé-grade builds** —
each one is a deeper, more complete artifact that demonstrates mastery of a
specific industry domain.

Every project lives in its own folder with:

* **Heavily commented, educational source code** that a reviewer can read top to
  bottom and learn from.
* A deep **`README.md`** covering: the design/architecture, the important
  engineering decisions, the end-to-end runtime flow, how the modules interact,
  how to build it, and a dedicated **"Build it from the ground up"** section that
  lays out *which module to write first* and how the pieces come together.

> **Note on building:** none of these were compiled in this environment (a
> bare-bones WSL host). Each README lists the exact toolchain and commands, plus
> a QEMU workflow where bare-metal or kernel code makes a real machine unsafe.

---

## The five projects

| # | Project | Folder | Language | Environment | Core domain |
|---|---------|--------|----------|-------------|-------------|
| 1 | NVMe-over-Fabrics user-space target + initiator | [01-nvmeof-userspace-target/](01-nvmeof-userspace-target/README.md) | C11 | User space (NVMe/TCP) | Polling-mode driver, zero-copy data path, SQ/CQ, fabrics |
| 2 | Simulated UFS/eMMC host controller & driver stack | [02-ufs-controller-driver/](02-ufs-controller-driver/README.md) | C++17 | User-space simulation of UFSHCI | UTP/UPIU, SCSI CDBs, task management, UniPro/M-PHY abstraction |
| 3 | Custom UEFI DXE driver for a block device | [03-uefi-dxe-block-driver/](03-uefi-dxe-block-driver/README.md) | C (EDK II) | UEFI firmware (DXE) | `EFI_BLOCK_IO_PROTOCOL` + async `BLOCK_IO2`, Driver Binding |
| 4 | Bare-metal multicore bootloader for ARMv8-A | [04-armv8-multicore-bootloader/](04-armv8-multicore-bootloader/README.md) | AArch64 asm + C | Bare metal (QEMU `virt`) | Reset vector, EL3→EL1, MMU, PSCI SMP bring-up |
| 5 | Zero-copy multi-threaded storage logger for an RTOS | [05-rtos-zerocopy-logger/](05-rtos-zerocopy-logger/README.md) | C++17 | RTOS model (host sim) | Lock-free SPSC ring, DMA streaming, priority inversion |

---

## How the projects relate

```
                       ┌──────────────────────────────────────────┐
                       │  Project 1: NVMe-oF (user space, TCP)     │
  storage protocol ───▶│  command capsules · SQ/CQ · polling       │
                       └──────────────────────────────────────────┘
                       ┌──────────────────────────────────────────┐
                       │  Project 2: UFS/eMMC controller + driver  │
  device protocol  ───▶│  UTP request descriptors · UPIU · SCSI    │
                       └──────────────────────────────────────────┘
                       ┌──────────────────────────────────────────┐
  firmware / boot  ───▶│  Project 3: UEFI DXE block driver         │
                       │  Project 4: ARMv8 multicore bootloader    │
                       └──────────────────────────────────────────┘
                       ┌──────────────────────────────────────────┐
  concurrency/RTOS ───▶│  Project 5: zero-copy RTOS logger         │
                       │  lock-free ring · DMA · real-time writer   │
                       └──────────────────────────────────────────┘
```

The recurring theme across all five is the **producer/consumer queue** — NVMe
submission/completion queues, UFS transfer-request lists, UEFI async I/O tokens,
and the RTOS lock-free ring are all variations on the same idea, expressed at
different layers of the stack.

## Suggested study order

1. **Project 1 (NVMe-oF)** — pure user space, builds on any Linux host. Teaches
   the queue-pair and polling model the others reuse.
2. **Project 2 (UFS)** — user-space simulation, no kernel risk. Adds the SCSI
   command set and the host-controller register/doorbell model.
3. **Project 5 (RTOS logger)** — user space, isolates the concurrency problem.
4. **Project 4 (bootloader)** — bare metal, run in QEMU.
5. **Project 3 (UEFI DXE)** — firmware, build with EDK II, run in OVMF/QEMU.

Each project README is self-contained; start with whichever domain you care
about most.
