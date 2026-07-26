/** @file
  DriverBinding.c - EFI_DRIVER_BINDING_PROTOCOL + driver entry point.

  This is the "spine" of a UEFI Driver-Model driver. The firmware never calls
  our block I/O functions directly at startup; instead it calls this driver
  binding to decide whether we manage a given controller handle, and to attach
  or detach our device from it.

  The three driver-binding functions form a strict contract:

    Supported(Controller) -> does this driver manage this handle?
        * Must have NO side effects. It only inspects protocols on Controller.
    Start(Controller)     -> begin managing it.
        * Allocate context, build the media + device path, install BlockIo,
          BlockIo2 and DevicePath on a NEW child handle.
    Stop(Controller)      -> stop managing it.
        * Uninstall the protocols and free everything Start() allocated.

  Because this is a virtual RAM disk with no parent bus, we bind to the firmware
  handle that owns the *device-path* of a synthetic platform node. On a real
  Snapdragon/PCIe target, Supported() would instead open the parent's
  EFI_PCI_IO_PROTOCOL (or platform device protocol) and check vendor/class IDs.
**/

#include "RamDiskDxe.h"

//
// A minimal vendor-defined device path used to name our virtual media. A real
// driver would inherit its parent's device path and append a node; here we
// synthesize a stable, unique path so the boot manager can reference the disk.
//
#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  EFI_DEVICE_PATH_PROTOCOL  End;
} RAM_DISK_DEVICE_PATH;
#pragma pack()

//
// GUID that identifies "our" RAM disk vendor device-path node.
// {8f7e6d5c-4b3a-2910-8f7e-6d5c4b3a2910}
//
STATIC CONST EFI_GUID mRamDiskVendorGuid = {
  0x8f7e6d5c, 0x4b3a, 0x2910,
  { 0x8f, 0x7e, 0x6d, 0x5c, 0x4b, 0x3a, 0x29, 0x10 }
};

STATIC CONST RAM_DISK_DEVICE_PATH mRamDiskDevicePathTemplate = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP,
      { (UINT8)sizeof (VENDOR_DEVICE_PATH), (UINT8)(sizeof (VENDOR_DEVICE_PATH) >> 8) } },
    // .Guid is filled in at runtime from mRamDiskVendorGuid
    { 0 }
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE,
    { (UINT8)sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

//
// Protocol templates copied into each private context. Revision constants come
// from the UEFI spec; the function pointers are our implementations.
//
STATIC CONST EFI_BLOCK_IO_PROTOCOL mBlockIoTemplate = {
  EFI_BLOCK_IO_PROTOCOL_REVISION,
  NULL,                 // Media - per instance
  RamDiskReset,
  RamDiskReadBlocks,
  RamDiskWriteBlocks,
  RamDiskFlushBlocks
};

STATIC CONST EFI_BLOCK_IO2_PROTOCOL mBlockIo2Template = {
  NULL,                 // Media - per instance
  RamDiskResetEx,
  RamDiskReadBlocksEx,
  RamDiskWriteBlocksEx,
  RamDiskFlushBlocksEx
};

//
// Has Start() already produced our single virtual disk? Because the RAM disk
// has no real parent bus, we guard against being started twice.
//
STATIC BOOLEAN  mRamDiskStarted = FALSE;

/**
  Supported() - decide whether this driver manages Controller.

  MUST be side-effect free. We only produce one synthetic RAM disk, so we accept
  exactly once and decline afterwards. A hardware driver would instead
  OpenProtocol(EFI_PCI_IO) BY_TEST and inspect the device's IDs.
**/
EFI_STATUS
EFIAPI
RamDiskDriverBindingSupported (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN EFI_DEVICE_PATH_PROTOCOL     *RemainingDevicePath OPTIONAL
  )
{
  if (mRamDiskStarted) {
    return EFI_ALREADY_STARTED;
  }
  //
  // Accept the platform "root" controller once. (In this virtual model the
  // firmware connects the image handle's controller; a real driver would gate
  // on the presence and identity of a parent bus protocol.)
  //
  return EFI_SUCCESS;
}

/**
  Start() - create the child block device and publish its protocols.
**/
EFI_STATUS
EFIAPI
RamDiskDriverBindingStart (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN EFI_DEVICE_PATH_PROTOCOL     *RemainingDevicePath OPTIONAL
  )
{
  EFI_STATUS             Status;
  RAM_DISK_PRIVATE_DATA  *Private;
  RAM_DISK_DEVICE_PATH   *DevPath;

  if (mRamDiskStarted) {
    return EFI_ALREADY_STARTED;
  }

  //
  // 1. Allocate and zero the private context.
  //
  Private = AllocateZeroPool (sizeof (RAM_DISK_PRIVATE_DATA));
  if (Private == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Private->Signature = RAM_DISK_PRIVATE_SIGNATURE;

  //
  // 2. Allocate the backing media memory and lay down a recognizable boot
  //    signature so a reader can sanity-check LBA 0.
  //
  Private->StorageSize = RAM_DISK_TOTAL_BYTES;
  Private->Storage     = AllocateZeroPool (Private->StorageSize);
  if (Private->Storage == NULL) {
    FreePool (Private);
    return EFI_OUT_OF_RESOURCES;
  }
  Private->Storage[510] = 0x55;   // classic boot-sector signature 0xAA55
  Private->Storage[511] = 0xAA;

  //
  // 3. Fill in the shared media descriptor. Both BlockIo and BlockIo2 point at
  //    this one EFI_BLOCK_IO_MEDIA, so a MediaId bump is visible to both.
  //
  Private->Media.MediaId          = 1;
  Private->Media.RemovableMedia   = FALSE;
  Private->Media.MediaPresent     = TRUE;
  Private->Media.LogicalPartition = FALSE;
  Private->Media.ReadOnly         = FALSE;
  Private->Media.WriteCaching     = FALSE;
  Private->Media.BlockSize        = RAM_DISK_BLOCK_SIZE;
  Private->Media.IoAlign          = 0;
  Private->Media.LastBlock        = RAM_DISK_LAST_LBA;

  //
  // 4. Copy the protocol templates and wire their Media pointers.
  //
  CopyMem (&Private->BlockIo,  &mBlockIoTemplate,  sizeof (EFI_BLOCK_IO_PROTOCOL));
  CopyMem (&Private->BlockIo2, &mBlockIo2Template, sizeof (EFI_BLOCK_IO2_PROTOCOL));
  Private->BlockIo.Media  = &Private->Media;
  Private->BlockIo2.Media = &Private->Media;

  //
  // 5. Build the device path for the child handle so the boot manager can name
  //    and boot from this disk.
  //
  DevPath = AllocateCopyPool (sizeof (mRamDiskDevicePathTemplate),
                              &mRamDiskDevicePathTemplate);
  if (DevPath == NULL) {
    FreePool (Private->Storage);
    FreePool (Private);
    return EFI_OUT_OF_RESOURCES;
  }
  CopyGuid (&DevPath->Vendor.Guid, &mRamDiskVendorGuid);
  Private->DevicePath = (EFI_DEVICE_PATH_PROTOCOL *)DevPath;

  //
  // 6. Install all three protocols atomically on a NEW child handle. Installing
  //    them together means partial-failure cleanup is handled for us.
  //
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Private->Handle,
                  &gEfiDevicePathProtocolGuid, Private->DevicePath,
                  &gEfiBlockIoProtocolGuid,    &Private->BlockIo,
                  &gEfiBlockIo2ProtocolGuid,   &Private->BlockIo2,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    FreePool (Private->DevicePath);
    FreePool (Private->Storage);
    FreePool (Private);
    return Status;
  }

  mRamDiskStarted = TRUE;
  DEBUG ((DEBUG_INFO, "[RamDiskDxe] Started: %u blocks x %u bytes = %u MiB\n",
          (UINT32)(RAM_DISK_LAST_LBA + 1), RAM_DISK_BLOCK_SIZE,
          RAM_DISK_TOTAL_BYTES / (1024 * 1024)));
  return EFI_SUCCESS;
}

/**
  Stop() - tear the child device down and release everything Start() made.
**/
EFI_STATUS
EFIAPI
RamDiskDriverBindingStop (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   Controller,
  IN UINTN                        NumberOfChildren,
  IN EFI_HANDLE                   *ChildHandleBuffer
  )
{
  EFI_STATUS             Status;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  RAM_DISK_PRIVATE_DATA  *Private;
  EFI_HANDLE             Child;

  if (NumberOfChildren == 0 || ChildHandleBuffer == NULL) {
    return EFI_SUCCESS;   // nothing bound
  }
  Child = ChildHandleBuffer[0];

  Status = gBS->HandleProtocol (Child, &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Private = RAM_DISK_FROM_BLOCK_IO (BlockIo);

  //
  // Uninstall the same set we installed. If any consumer still holds the
  // protocol open, UEFI returns EFI_ACCESS_DENIED and we must not free.
  //
  Status = gBS->UninstallMultipleProtocolInterfaces (
                  Private->Handle,
                  &gEfiDevicePathProtocolGuid, Private->DevicePath,
                  &gEfiBlockIoProtocolGuid,    &Private->BlockIo,
                  &gEfiBlockIo2ProtocolGuid,   &Private->BlockIo2,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  FreePool (Private->DevicePath);
  FreePool (Private->Storage);
  FreePool (Private);
  mRamDiskStarted = FALSE;
  return EFI_SUCCESS;
}

//
// The driver-binding instance the firmware discovers and calls.
// Version 0x10 is a conventional value; higher versions win when multiple
// drivers claim the same controller.
//
EFI_DRIVER_BINDING_PROTOCOL gRamDiskDriverBinding = {
  RamDiskDriverBindingSupported,
  RamDiskDriverBindingStart,
  RamDiskDriverBindingStop,
  0x10,
  NULL,
  NULL
};

/**
  Driver entry point. Registers the driver binding (and component-name) protocol
  with the firmware using the standard EDK II helper, which installs them on the
  driver's own image handle.
**/
EFI_STATUS
EFIAPI
RamDiskDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  return EfiLibInstallDriverBindingComponentName2 (
           ImageHandle,
           SystemTable,
           &gRamDiskDriverBinding,
           ImageHandle,
           NULL,
           &gRamDiskComponentName2
           );
}
