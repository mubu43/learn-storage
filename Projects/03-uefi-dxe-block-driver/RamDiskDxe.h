/** @file
  RamDiskDxe.h - shared definitions for a UEFI Driver-Model block device driver.

  Project 2 (portfolio) - Custom UEFI DXE Driver for a Custom Block Device.

  This driver is intentionally a full **UEFI Driver Model** driver, not a
  one-shot "install a protocol at entry point" driver (that simpler style is
  shown in ../../Introduction/stage4-uefi-driver). A Driver-Model driver:

    * publishes an EFI_DRIVER_BINDING_PROTOCOL with Supported()/Start()/Stop(),
    * is "connected" to a controller handle by the firmware's ConnectController
      logic (or `connect -r` at the UEFI shell),
    * produces BOTH synchronous EFI_BLOCK_IO_PROTOCOL and asynchronous
      EFI_BLOCK_IO2_PROTOCOL on the child handle it creates,
    * attaches a Device Path so the boot manager can name and boot the device,
    * publishes EFI_COMPONENT_NAME2_PROTOCOL so tools can print a human name.

  The "hardware" it drives is a virtual RAM disk described by a small platform
  device path. On a real board (e.g. a DragonBoard / Snapdragon dev target) the
  same Supported()/Start() shape would instead match a PCIe or platform handle
  and ioremap() a controller BAR.
**/
#ifndef RAM_DISK_DXE_H_
#define RAM_DISK_DXE_H_

#include <Uefi.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/UefiLib.h>

#include <Protocol/BlockIo.h>
#include <Protocol/BlockIo2.h>
#include <Protocol/DevicePath.h>
#include <Protocol/DriverBinding.h>
#include <Protocol/ComponentName2.h>

//
// Geometry of the virtual media. 8 MiB of 512-byte blocks.
//
#define RAM_DISK_BLOCK_SIZE   512
#define RAM_DISK_TOTAL_BYTES  (8 * 1024 * 1024)
#define RAM_DISK_LAST_LBA     ((RAM_DISK_TOTAL_BYTES / RAM_DISK_BLOCK_SIZE) - 1)

//
// Signature for the private context, recovered from a public protocol pointer
// with the CR() (CONTAINING_RECORD) macro inside every callback.
//
#define RAM_DISK_PRIVATE_SIGNATURE  SIGNATURE_32 ('r', 'd', 's', 'k')

//
// Per-device private context. One of these is allocated in Start() for each
// child block device the driver produces.
//
typedef struct {
  UINT32                       Signature;

  EFI_HANDLE                   Handle;        // child handle we created

  //
  // Public protocol instances installed on Handle. Their addresses are what
  // callers receive; CR() maps them back to this struct.
  //
  EFI_BLOCK_IO_PROTOCOL        BlockIo;       // synchronous
  EFI_BLOCK_IO_MEDIA           Media;         // shared media descriptor
  EFI_BLOCK_IO2_PROTOCOL       BlockIo2;      // asynchronous

  EFI_DEVICE_PATH_PROTOCOL     *DevicePath;   // full path installed on Handle

  //
  // The actual backing storage (allocated pre-boot pool memory).
  //
  UINT8                        *Storage;
  UINTN                        StorageSize;
} RAM_DISK_PRIVATE_DATA;

//
// CR() helpers: recover the private record from each public protocol pointer.
//
#define RAM_DISK_FROM_BLOCK_IO(a) \
  CR (a, RAM_DISK_PRIVATE_DATA, BlockIo, RAM_DISK_PRIVATE_SIGNATURE)

#define RAM_DISK_FROM_BLOCK_IO2(a) \
  CR (a, RAM_DISK_PRIVATE_DATA, BlockIo2, RAM_DISK_PRIVATE_SIGNATURE)

//
// Global driver-binding instance (defined in DriverBinding.c).
//
extern EFI_DRIVER_BINDING_PROTOCOL   gRamDiskDriverBinding;
extern EFI_COMPONENT_NAME2_PROTOCOL  gRamDiskComponentName2;

//
// ---- EFI_DRIVER_BINDING_PROTOCOL entry points (DriverBinding.c) ----
//
EFI_STATUS
EFIAPI
RamDiskDriverBindingSupported (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN EFI_DEVICE_PATH_PROTOCOL     *RemainingDevicePath OPTIONAL
  );

EFI_STATUS
EFIAPI
RamDiskDriverBindingStart (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN EFI_DEVICE_PATH_PROTOCOL     *RemainingDevicePath OPTIONAL
  );

EFI_STATUS
EFIAPI
RamDiskDriverBindingStop (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN UINTN                        NumberOfChildren,
  IN EFI_HANDLE                   *ChildHandleBuffer
  );

//
// ---- Synchronous EFI_BLOCK_IO_PROTOCOL (BlockIo.c) ----
//
EFI_STATUS EFIAPI RamDiskReset       (EFI_BLOCK_IO_PROTOCOL *This, BOOLEAN ExtendedVerification);
EFI_STATUS EFIAPI RamDiskReadBlocks  (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba, UINTN BufferSize, VOID *Buffer);
EFI_STATUS EFIAPI RamDiskWriteBlocks (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba, UINTN BufferSize, VOID *Buffer);
EFI_STATUS EFIAPI RamDiskFlushBlocks (EFI_BLOCK_IO_PROTOCOL *This);

//
// ---- Asynchronous EFI_BLOCK_IO2_PROTOCOL (BlockIo2.c) ----
//
EFI_STATUS EFIAPI RamDiskResetEx      (EFI_BLOCK_IO2_PROTOCOL *This, BOOLEAN ExtendedVerification);
EFI_STATUS EFIAPI RamDiskReadBlocksEx (EFI_BLOCK_IO2_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba, EFI_BLOCK_IO2_TOKEN *Token, UINTN BufferSize, VOID *Buffer);
EFI_STATUS EFIAPI RamDiskWriteBlocksEx(EFI_BLOCK_IO2_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba, EFI_BLOCK_IO2_TOKEN *Token, UINTN BufferSize, VOID *Buffer);
EFI_STATUS EFIAPI RamDiskFlushBlocksEx(EFI_BLOCK_IO2_PROTOCOL *This, EFI_BLOCK_IO2_TOKEN *Token);

//
// Shared helper used by both the sync and async paths: validate parameters and
// perform the actual memory copy against the RAM media.
//
EFI_STATUS
RamDiskTransfer (
  IN RAM_DISK_PRIVATE_DATA  *Private,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN OUT VOID               *Buffer,
  IN BOOLEAN                IsWrite
  );

#endif // RAM_DISK_DXE_H_
