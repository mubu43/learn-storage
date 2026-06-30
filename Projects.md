## 1. Storage & Protocol Level Projects

### Custom NVMe-over-Fabrics (NVMe-oF) Target or Initiator (User-space)

Instead of writing a standard kernel driver, build a lightweight, user-space NVMe controller or initiator using **SPDK (Storage Performance Development Kit)**.

* **What you’ll do:** Implement a basic NVMe command parser (Admin and I/O queues) in C. Focus on zero-copy data paths and polling-mode drivers rather than interrupt-driven processing.
* **Why it fits:** It directly leverages your NVMe/storage background while demonstrating your understanding of high-performance, modern storage architectures.

### Simulated UFS/eMMC Controller & Driver Stack

Build a software-defined, simulated UFS host controller in Linux or as a UEFI DXE driver.

* **What you’ll do:** Write a virtual PCIe/platform device in the Linux kernel that mimics a UFS host controller (using the UFS HCI spec). Implement the M-PHY/UniPro layer in software abstraction and write the corresponding driver to handle SCSI Command Descriptor Blocks (CDBs) and task management requests.
* **Why it fits:** It proves you don't just *use* storage specs; you understand the inner workings of the UFS/eMMC protocol layers.

---

## 2. Firmware & Bootloader (UEFI / Snapdragon Specific)

### Custom UEFI DXE Driver for a Custom Block Device

Develop a UEFI Driver Execution Environment (DXE) driver from scratch using the EDK II environment.

* **What you’ll do:** Write a driver that implements the `EFI_BLOCK_IO_PROTOCOL`. You can map this driver to a virtual RAM disk or a custom hardware peripheral on an ARM/Snapdragon development board (like a DragonBoard). Ensure it handles synchronous/asynchronous I/O and integrates with the UEFI boot manager.
* **Why it fits:** Directly maps to your "Windows/boot storage" and "UEFI" requirements.

### Bare-Metal Multicore Bootloader for ARMv8-A

Write a first-stage or second-stage bootloader for a multi-core ARM platform (or a QEMU emulated ARM64 machine).

* **What you’ll do:** Handle the reset vector, initialize the MMU, set up Exception Levels (EL3 to EL1 transition), and bring up secondary CPU cores (SMP boot sequence using PSCI - Power State Coordination Interface). Once cores are up, load a minimal custom payload from a simulated eMMC/storage block.
* **Why it fits:** Validates your "multiprocessor architecture" and "firmware development" keywords perfectly.

---

## 3. Concurrency & RTOS (Snapdragon-adjacent)

### Zero-Copy Multi-threaded Storage Logger for an RTOS

Develop a real-time data logging system on a popular RTOS (like FreeRTOS or Zephyr) targeting an ARM Cortex-R or Cortex-A processor.

* **What you’ll do:** Implement a lock-free ring buffer (SPSC or MPMC) in C++ to pass high-frequency sensor or telemetry data to a storage writer thread. The writer thread must stream this data to an SD/eMMC card using direct DMA transfers without blocking the real-time telemetry collection threads.
* **Why it fits:** Showcases your real-time/embedded programming concepts, multithreading proficiency, and analytical problem-solving regarding race conditions and priority inversions.

---