# Project 3 — Custom UEFI DXE Driver for a Custom Block Device

> **Goal:** Write a full **UEFI Driver-Model** DXE driver from scratch that
> publishes a virtual RAM disk through both the synchronous
> `EFI_BLOCK_IO_PROTOCOL` **and** the asynchronous `EFI_BLOCK_IO2_PROTOCOL`,
> attaches a Device Path so the **UEFI boot manager** can bind and boot it, and
> follows the proper `EFI_DRIVER_BINDING_PROTOCOL` `Supported`/`Start`/`Stop`
> lifecycle — the way a real storage driver (NVMe, UFS, SD/eMMC) is written for
> firmware.

This is the project from [`../../Projects.md`](../../Projects.md) §2 — *"Custom
UEFI DXE Driver for a Custom Block Device"*. A deliberately **simpler**,
single-handle "install at entry point" version lives in
[`../../Introduction/stage4-uefi-driver`](../../Introduction/stage4-uefi-driver);
this portfolio version is the real thing: a driver-binding driver that the
firmware *connects* to a controller, produces a child device, and can be
detached cleanly.

---

## 1. What it is

A UEFI DXE driver (`RamDiskDxe`) that, once connected, creates a child block
device backed by 8 MiB of pre-boot pool memory and exposes it to the rest of
firmware:

| Consumer | Uses | Result |
| --- | --- | --- |
| Boot manager | Device Path + BlockIo | can add/boot a boot option pointing at the disk |
| FAT / partition drivers | BlockIo / BlockIo2 | can mount a filesystem on it (`FS0:`) |
| UEFI shell (`dblk`, `map`) | BlockIo | can dump sectors, list the device |
| `drivers` / `devtree` | ComponentName2 | prints "Virtual RAM Disk DXE Driver" |

---

## 2. Architecture

```
                        ┌──────────────────────────────────────────────┐
                        │                UEFI Firmware (DXE)            │
                        │                                               │
  ConnectController ───▶│  gRamDiskDriverBinding                        │
                        │     ├─ Supported(Controller)  ── may I drive? │
                        │     ├─ Start(Controller)      ── build child  │
                        │     └─ Stop(Controller)       ── tear down    │
                        │                    │                          │
                        │            creates child handle               │
                        │                    ▼                          │
                        │   ┌───────────────────────────────────────┐   │
                        │   │  Child handle (the "disk")            │   │
                        │   │   • EFI_DEVICE_PATH_PROTOCOL          │◀──┼── boot manager names/boots it
                        │   │   • EFI_BLOCK_IO_PROTOCOL  (sync)     │◀──┼── FAT driver, shell
                        │   │   • EFI_BLOCK_IO2_PROTOCOL (async)    │◀──┼── async consumers
                        │   └───────────────┬───────────────────────┘   │
                        │                   │ RamDiskTransfer()          │
                        │                   ▼                            │
                        │        8 MiB pool memory (the media)           │
                        └──────────────────────────────────────────────┘
```

### Modules

| File | Responsibility |
| --- | --- |
| [RamDiskDxe.h](RamDiskDxe.h) | Private context (`RAM_DISK_PRIVATE_DATA`), geometry constants, CR() macros, and all function prototypes. |
| [DriverBinding.c](DriverBinding.c) | The **spine**: entry point + `EFI_DRIVER_BINDING_PROTOCOL` (`Supported`/`Start`/`Stop`). Builds the media, device path, and installs the protocols on a child handle. |
| [BlockIo.c](BlockIo.c) | Synchronous `EFI_BLOCK_IO_PROTOCOL` + the shared `RamDiskTransfer()` validation/copy core. |
| [BlockIo2.c](BlockIo2.c) | Asynchronous `EFI_BLOCK_IO2_PROTOCOL` — token/event completion contract. |
| [ComponentName.c](ComponentName.c) | `EFI_COMPONENT_NAME2_PROTOCOL` — human-readable names for tools. |
| [RamDiskDxe.inf](RamDiskDxe.inf) | EDK II build recipe: module type, entry point, sources, library/protocol dependencies. |

---

## 3. Key UEFI concepts (so the code reads clearly)

* **Handle + Protocol = object + interface.** UEFI is object-oriented C. A
  *handle* is an opaque object; a *protocol* is a `{GUID, function-table}`
  interface attached to it. Our driver creates one child handle and attaches
  four protocols to it.
* **The CR() macro is "this pointer" recovery.** Every callback receives only a
  pointer to the *public* protocol it implements. `CR()` (CONTAINING_RECORD)
  walks back from that pointer to the enclosing `RAM_DISK_PRIVATE_DATA`, which is
  how one driver image can manage many device instances.
* **Driver Binding vs. entry-point install.** The simple intro driver installs
  BlockIo directly at its entry point. A real driver instead publishes
  *driver binding* and lets the firmware decide *when* and *to what* it binds —
  that is what makes it participate in `connect`/`disconnect`, hot-plug, and
  orderly teardown.
* **Device Path = the bootable name.** The boot manager stores boot options as
  device paths, not handles (handles don't survive reboot). Producing a stable
  device-path node is what makes the disk *boot-selectable*.

---

## 4. How it works end-to-end

1. **Load & register.** The firmware loads the driver image and calls
   `RamDiskDxeEntryPoint`, which calls
   `EfiLibInstallDriverBindingComponentName2` to publish `gRamDiskDriverBinding`
   and `gRamDiskComponentName2` on the image handle. The driver is now *idle*,
   waiting to be connected.
2. **Connect.** The platform (or `connect -r` at the shell) invokes
   `Supported()` on candidate controllers. Ours accepts once (a real driver
   checks for a parent bus protocol + device IDs here).
3. **Start.** `Start()` allocates the private context, allocates 8 MiB of pool
   memory, stamps a `0x55AA` boot signature at LBA 0, fills the
   `EFI_BLOCK_IO_MEDIA` descriptor (block size, last LBA, present, writable),
   copies the BlockIo/BlockIo2 templates, builds a vendor Device Path, and calls
   `InstallMultipleProtocolInterfaces` to publish **DevicePath + BlockIo +
   BlockIo2** atomically on a new child handle.
4. **Use.** Any firmware component now calls `ReadBlocks`/`WriteBlocks` (sync) or
   `ReadBlocksEx`/`WriteBlocksEx` (async). All of them funnel into
   `RamDiskTransfer()`, which validates parameters in spec order and then copies
   against the RAM media.
5. **Stop.** `Stop()` uninstalls exactly the protocol set it installed. If any
   consumer still holds a protocol open, UEFI returns `EFI_ACCESS_DENIED` and the
   driver correctly refuses to free memory. Otherwise it frees the device path,
   the media, and the context.

### The bind → I/O → unbind lifecycle (sequence)

```mermaid
sequenceDiagram
    participant FW as UEFI Firmware
    participant DB as DriverBinding
    participant CH as Child Handle
    participant CN as Consumer (FAT/shell)
    FW->>DB: Supported(Controller)
    DB-->>FW: EFI_SUCCESS
    FW->>DB: Start(Controller)
    DB->>CH: InstallMultipleProtocolInterfaces(DevicePath, BlockIo, BlockIo2)
    CN->>CH: ReadBlocks / ReadBlocksEx(token)
    CH-->>CN: data + (async) SignalEvent(token->Event)
    FW->>DB: Stop(Controller, child)
    DB->>CH: UninstallMultipleProtocolInterfaces(...)
    DB-->>FW: EFI_SUCCESS (memory freed)
```

---

## 5. Important design decisions

* **Full Driver Model, not a shortcut install.** The whole value of this project
  over the intro version is the `Supported`/`Start`/`Stop` contract. It is what
  lets firmware manage the device (connect, disconnect, reconnect) and what a
  real NVMe/UFS/SD driver must implement.
* **One shared media descriptor for both protocols.** `BlockIo.Media` and
  `BlockIo2.Media` point at the *same* `EFI_BLOCK_IO_MEDIA`. A media change
  (bumping `MediaId`) is therefore visible through both interfaces at once —
  required by the spec and a common source of bugs when done wrong.
* **All validation in one place (`RamDiskTransfer`).** The sync and async paths
  share a single validator that checks `MediaId`, read-only, NULL buffer,
  zero-length, block-multiple size, and **LBA range** — in the exact order the
  UEFI spec mandates, returning the exact status codes (`EFI_MEDIA_CHANGED`,
  `EFI_WRITE_PROTECTED`, `EFI_BAD_BUFFER_SIZE`, `EFI_INVALID_PARAMETER`). This
  prevents the sync and async paths from silently diverging.
* **Async contract honored even though RAM is instant.** `ReadBlocksEx` returns
  `EFI_SUCCESS` ("queued") and signals `Token->Event` after storing
  `Token->TransactionStatus` — the exact shape a DMA driver uses from its
  interrupt handler. Only the "data lands later" timing differs, so the code is a
  faithful template for real async hardware. When `Token->Event` is NULL, it
  correctly degrades to synchronous behavior as the spec requires.
* **Atomic install/uninstall.** Using `InstallMultipleProtocolInterfaces` /
  `UninstallMultipleProtocolInterfaces` means partial-failure rollback is handled
  by the firmware, and consumers never see a handle with an inconsistent protocol
  set.
* **Stop() respects open protocols.** Freeing memory while a consumer still holds
  BlockIo open would be a use-after-free in firmware. The driver checks the
  uninstall status and bails out on `EFI_ACCESS_DENIED`.

### Security / robustness notes

* The **LBA range check** in `RamDiskTransfer()` is the primary defense: it
  rejects any request where `Lba > LastBlock` or the request would run past the
  end of media *before* any `CopyMem`, preventing out-of-bounds read/write of
  firmware memory.
* Write-protect and media-id checks prevent stale-handle and read-only-violation
  classes of bug.
* All allocations are checked; every failure path frees exactly what it
  allocated, so a resource-exhaustion attack can't leak pool memory.

---

## 6. How the modules interact

```
DriverBinding.c ──installs──▶ BlockIo.c   functions  (sync protocol table)
                ──installs──▶ BlockIo2.c  functions  (async protocol table)
                ──installs──▶ ComponentName.c         (names)
                ──builds────▶ Device Path             (bootable identity)

BlockIo.c   ──defines──▶ RamDiskTransfer()  ◀──calls── BlockIo2.c
            (single validate+copy core shared by both protocols)

All files ──include──▶ RamDiskDxe.h  (private context + CR() macros + prototypes)
```

* `DriverBinding.c` is the only file that touches handles and the firmware
  database; the BlockIo files only ever see a validated private context.
* `RamDiskTransfer()` is the single choke point where bytes actually move, which
  is exactly where a hardware port would swap `CopyMem` for a DMA submission.

---

## 7. Build & run

This is EDK II firmware code; it builds inside an EDK II workspace, not with a
plain host compiler.

```bash
# 1. Drop this module into an EDK II package, e.g. MdeModulePkg/, or a custom
#    package, and add it to your platform .dsc [Components] section:
#      YourPkg/RamDiskDxe/RamDiskDxe.inf

# 2. Set up EDK II once:
git clone https://github.com/tianocore/edk2.git
cd edk2 && git submodule update --init
source edksetup.sh
make -C BaseTools               # first time only

# 3. Build just this module (example targets):
build -p YourPkg/YourPkg.dsc -m YourPkg/RamDiskDxe/RamDiskDxe.inf \
      -a X64 -t GCC5           # or -a AARCH64 for a Snapdragon/ARM target

# 4. Test under QEMU + OVMF/AAVMF at the UEFI shell:
FS0:\> load RamDiskDxe.efi
FS0:\> connect -r
FS0:\> drivers            # shows "Virtual RAM Disk DXE Driver"
FS0:\> map -r             # a new BlockIo device appears
FS0:\> dblk BLKx 0 1      # dump LBA 0 -> ends in 55 AA
```

> Not compiled in this environment (bare WSL, no EDK II tree). The steps above
> are the exact EDK II toolchain workflow.

### Targeting a real board (Snapdragon / DragonBoard / any ARM64)

Build with `-a AARCH64`. The only code change to drive *real* silicon instead of
RAM is inside `Supported()`/`Start()`: open the parent bus protocol
(`EFI_PCI_IO_PROTOCOL` or a platform device protocol), match the controller IDs,
`Map()`/ioremap the register BAR, and replace the `CopyMem` in `RamDiskTransfer`
with a DMA descriptor submission. Everything else — the protocol tables, the
lifecycle, the device path, the validation — stays identical.

---

## 8. Build it from the ground up

Order that keeps you testable at each step:

1. **The `.inf` and a do-nothing entry point.** Get the module to *build* and
   *load* first (`ENTRY_POINT` returns `EFI_SUCCESS`). A driver you can't load is
   a driver you can't debug. Confirm it appears after `load`.
2. **The private context + geometry (`RamDiskDxe.h`).** Define
   `RAM_DISK_PRIVATE_DATA`, the CR() macros, and the media constants. This is the
   contract every later function relies on.
3. **Driver binding skeleton.** Implement `Supported()` (accept once) and a
   `Start()` that only allocates the context and installs a *device path* — no
   BlockIo yet. Confirm a child handle appears in `devtree`.
4. **Synchronous BlockIo + `RamDiskTransfer()`.** Add the media descriptor and the
   sync read/write with full validation. This is the first point you can `dblk`
   real sectors — the milestone that proves the plumbing.
5. **Asynchronous BlockIo2.** Layer the token/event contract on top of the same
   `RamDiskTransfer()`. Test both the event and the NULL-event (degrade-to-sync)
   paths.
6. **ComponentName2 + a real device path.** Add human names and finalize the
   device path so the boot manager can create a boot option. Now the disk is
   nameable and bootable.
7. **`Stop()` and cleanup.** Implement teardown last and test `disconnect` — make
   sure open-protocol refcounting is respected and no pool memory leaks.
8. **Only then, port to hardware.** Swap the accept-once `Supported()` for a real
   bus match and the `CopyMem` for DMA. Doing this before steps 4–5 work is how
   people spend days debugging the wrong layer.

---

## 9. Glossary

| Term | Meaning |
| --- | --- |
| **DXE** | Driver Execution Environment — the UEFI phase where most drivers run. |
| **Driver Binding** | The `Supported`/`Start`/`Stop` protocol that governs which handles a driver manages. |
| **Handle / Protocol** | An object / a `{GUID, function table}` interface attached to it. |
| **BLOCK_IO / BLOCK_IO2** | Synchronous / asynchronous block-device interfaces. |
| **Media descriptor** | `EFI_BLOCK_IO_MEDIA` — block size, last LBA, present/removable/read-only flags. |
| **Device Path** | The persistent, reboot-stable "name" of a device the boot manager uses. |
| **Token/Event** | The async completion handshake: fill `TransactionStatus`, then `SignalEvent`. |
| **CR() / CONTAINING_RECORD** | Recovers a private struct from a pointer to one of its members. |
| **Depex** | Dependency expression — which protocols must exist before a driver is dispatched. |
| **OVMF / AAVMF** | The UEFI firmware images that run under QEMU for X64 / AARCH64. |
