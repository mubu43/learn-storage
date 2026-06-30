# Stage 4 — A UEFI DXE Block Storage Driver (Firmware / Bare-Metal)

> **Goal:** Cross into the firmware world. Write a UEFI **DXE driver** that
> publishes a storage device through `EFI_BLOCK_IO_PROTOCOL` *before any
> operating system exists*, and reads a boot sector from it.

Before an OS loads, UEFI firmware is responsible for discovering storage,
initializing it, and reading the bootloader off it. UEFI is modular C built
with the **EDK II** toolkit. This stage implements a real DXE driver that:

1. Allocates pre-boot memory as a 1 MiB RAM-backed disk.
2. Writes a dummy **boot sector** at LBA 0 ending in the classic `0x55AA`
   signature.
3. Installs `EFI_BLOCK_IO_PROTOCOL` on a new handle so the rest of the firmware
   can use the device like any enumerated disk.
4. Reads LBA 0 back **through its own protocol** and verifies the signature —
   the pre-boot equivalent of the firmware reading a boot sector to start an OS.

This is structurally identical to how a production storage driver (e.g. for the
NVMe controller emulated in Stage 3) makes a device usable during boot.

---

## The UEFI concepts this demonstrates

| Concept | Where |
| --- | --- |
| **Handle + Protocol model** (UEFI's OO-in-C) | `InstallMultipleProtocolInterfaces` attaches `EFI_BLOCK_IO_PROTOCOL` to a new handle |
| **Boot Services** API | `gBS->AllocatePool` (via `AllocateZeroPool`), install/read calls |
| **Containing Record (`CR`)** | `RAM_BLOCK_IO_PRIVATE_FROM_BLOCK_IO` recovers private context from the public protocol pointer in each callback |
| **`EFI_BLOCK_IO_MEDIA`** geometry | block size, `LastBlock`, removable/read-only flags |
| **Block I/O service contract** | `ReadBlocks`/`WriteBlocks` enforce media-id, block-size alignment and range checks per the UEFI spec |
| **DXE driver entry point** | `RamBlockIoDxeEntryPoint`, declared in the `.inf` |

---

## What you learn
UEFI architecture and phases (here, DXE), the handle/protocol model, the
boot-services API, how a block storage interface is described and published to
firmware, and how storage is made available *before the OS even exists*.

---

## Building with EDK II

This is a standard out-of-tree EDK II module. You need the EDK II tree set up
once.

### 1. Get and set up EDK II
```bash
git clone https://github.com/tianocore/edk2.git
cd edk2
git submodule update --init
make -C BaseTools          # build the EDK II build tools
source edksetup.sh         # sets WORKSPACE, PACKAGES_PATH, etc.
```

### 2. Drop this module into a package
The simplest approach is to copy this folder into an existing package, e.g.:
```bash
cp -r /path/to/stage4-uefi-driver edk2/MdeModulePkg/RamBlockIoDxe
```
Then add the module to that package's `.dsc` under `[Components]`:
```
MdeModulePkg/RamBlockIoDxe/RamBlockIoDxe.inf
```

### 3. Build the module
```bash
build -p MdeModulePkg/MdeModulePkg.dsc \
      -m MdeModulePkg/RamBlockIoDxe/RamBlockIoDxe.inf \
      -a X64 -t GCC5
```
The result is `RamBlockIoDxe.efi` under `Build/.../X64/`.

### 4. Run it under QEMU + OVMF
OVMF is the UEFI firmware build for QEMU. Put the `.efi` on a FAT image or in
the virtual EFI System Partition, boot to the UEFI shell, and load it:
```
Shell> load fs0:\RamBlockIoDxe.efi
```
Watch the firmware debug log (OVMF can log to a serial port / file) for the
`RamBlockIoDxe:` messages, including `boot sector verified (signature 0x55AA
found)`. After loading, `map -r` will show the new block device.

> Tip: configure OVMF debug output with
> `-debugcon file:debug.log -global isa-debugcon.iobase=0x402` on the QEMU
> command line to capture the `DEBUG()` prints.

---

## Notes & limitations
* For brevity the driver installs the protocol at its entry point and keeps it
  for the firmware's lifetime. A production driver would follow the
  **UEFI Driver Model** (`EFI_DRIVER_BINDING_PROTOCOL` with Supported/Start/Stop)
  and provide an unload path that uninstalls the protocol and frees memory.
* The `FILE_GUID` in the `.inf` must be unique; regenerate it if you copy this
  module alongside others.

## Files
```
stage4-uefi-driver/
├── RamBlockIoDxe.c     # the DXE driver: media setup, BlockIo services, self-test
├── RamBlockIoDxe.h     # private data structure + protocol prototypes
├── RamBlockIoDxe.inf   # EDK II module description (build recipe)
└── README.md
```

## The finish line
With Stage 4 you've traversed the entire storage stack — from a user-space
simulation, into the OS kernel, down to the NVMe protocol, and finally into the
firmware that runs before the OS. That is the full vertical slice a storage
systems role expects.
