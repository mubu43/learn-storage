/** @file
  RamBlockIoDxe.c - a minimal UEFI DXE driver that publishes a RAM-backed
  storage device through EFI_BLOCK_IO_PROTOCOL.

  Stage 4 - The Boot Environment (UEFI & Bare-Metal)

  WHAT THIS DRIVER DOES
  ---------------------
  At its entry point the driver:
    1. Allocates a chunk of pre-boot memory to serve as the storage media.
    2. Lays down a dummy "boot sector" in LBA 0 (ending with the 0x55AA
       signature) so there is something recognizable to read back.
    3. Fills in an EFI_BLOCK_IO_MEDIA descriptor (block size, last LBA, ...).
    4. Installs EFI_BLOCK_IO_PROTOCOL on a fresh handle. From this moment any
       firmware component or boot manager can call ReadBlocks()/WriteBlocks()
       on our device as if it were a real disk found during enumeration.
    5. As a self-test, reads LBA 0 back through the very protocol it installed
       and verifies the boot signature.

  This mirrors how a real storage DXE driver (e.g. for an NVMe controller like
  the one emulated in Stage 3) makes a device usable before the OS loads.

  HOW THE UEFI MODEL WORKS HERE
  -----------------------------
    * Handle + Protocol: UEFI is object-oriented in C. A "handle" is an object;
      "protocols" are interfaces (GUID + function table) attached to it. We
      create a handle and attach EFI_BLOCK_IO_PROTOCOL to it.
    * Boot Services: gBS->AllocatePool / InstallMultipleProtocolInterfaces /
      HandleProtocol are the firmware's runtime API while booting.
    * CR() macro: lets a callback recover its private context from the public
      protocol pointer it was handed.
**/

#include "RamBlockIoDxe.h"

//
// A template for the protocol/media we install. Revision 1 is the base
// EFI_BLOCK_IO_PROTOCOL revision defined by the UEFI specification.
//
STATIC CONST EFI_BLOCK_IO_PROTOCOL  mBlockIoTemplate = {
  EFI_BLOCK_IO_PROTOCOL_REVISION,
  NULL,                      // Media - filled in per device instance
  RamBlockIoReset,
  RamBlockIoReadBlocks,
  RamBlockIoWriteBlocks,
  RamBlockIoFlushBlocks
};

/**
  Reset the block device. For a RAM disk there is no hardware to reset, so we
  simply return success.
**/
EFI_STATUS
EFIAPI
RamBlockIoReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

/**
  Read BufferSize bytes (a whole number of blocks) starting at Lba into Buffer.

  Performs the validation the UEFI spec mandates: media-id match, alignment to
  the block size, and a range check against the end of the device.
**/
EFI_STATUS
EFIAPI
RamBlockIoReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  )
{
  RAM_BLOCK_IO_PRIVATE_DATA  *Private;
  UINTN                      Offset;
  UINTN                      NumBlocks;

  Private = RAM_BLOCK_IO_PRIVATE_FROM_BLOCK_IO (This);

  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (MediaId != Private->Media.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  // Transfers must be a multiple of the block size.
  if ((BufferSize % Private->Media.BlockSize) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }

  // Range check: the last LBA touched must be within the device.
  NumBlocks = BufferSize / Private->Media.BlockSize;
  if ((Lba + NumBlocks - 1) > Private->Media.LastBlock) {
    return EFI_INVALID_PARAMETER;
  }

  Offset = (UINTN)(Lba * Private->Media.BlockSize);
  CopyMem (Buffer, Private->Storage + Offset, BufferSize);

  return EFI_SUCCESS;
}

/**
  Write BufferSize bytes (a whole number of blocks) from Buffer to Lba.
**/
EFI_STATUS
EFIAPI
RamBlockIoWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  RAM_BLOCK_IO_PRIVATE_DATA  *Private;
  UINTN                      Offset;
  UINTN                      NumBlocks;

  Private = RAM_BLOCK_IO_PRIVATE_FROM_BLOCK_IO (This);

  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (MediaId != Private->Media.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if (Private->Media.ReadOnly) {
    return EFI_WRITE_PROTECTED;
  }

  if ((BufferSize % Private->Media.BlockSize) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }

  NumBlocks = BufferSize / Private->Media.BlockSize;
  if ((Lba + NumBlocks - 1) > Private->Media.LastBlock) {
    return EFI_INVALID_PARAMETER;
  }

  Offset = (UINTN)(Lba * Private->Media.BlockSize);
  CopyMem (Private->Storage + Offset, Buffer, BufferSize);

  return EFI_SUCCESS;
}

/**
  Flush cached writes. RAM is the backing store, so nothing to flush.
**/
EFI_STATUS
EFIAPI
RamBlockIoFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return EFI_SUCCESS;
}

/**
  Lay down a recognizable dummy boot sector at LBA 0.

  A real master boot record / volume boot record ends with the two-byte
  signature 0x55 0xAA at offset 510. We write a short marker string plus that
  signature so the self-test (and any boot code) can recognize the sector.
**/
STATIC
VOID
InitializeBootSector (
  IN UINT8  *Media
  )
{
  STATIC CONST CHAR8  Marker[] = "STAGE4-UEFI-BOOT";

  ZeroMem (Media, RAM_DISK_BLOCK_SIZE);
  CopyMem (Media, Marker, sizeof (Marker) - 1);

  // Standard boot-sector signature at the end of the first 512-byte block.
  Media[510] = 0x55;
  Media[511] = 0xAA;
}

/**
  Driver entry point. Allocates the device, installs the protocol and runs a
  read-back self-test.

  @param ImageHandle  The firmware-allocated handle for this driver image.
  @param SystemTable  Pointer to the EFI System Table.
**/
EFI_STATUS
EFIAPI
RamBlockIoDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                 Status;
  RAM_BLOCK_IO_PRIVATE_DATA  *Private;
  UINT8                      Sector[RAM_DISK_BLOCK_SIZE];

  DEBUG ((DEBUG_INFO, "RamBlockIoDxe: entry point\n"));

  //
  // 1) Allocate and zero the private context.
  //
  Private = AllocateZeroPool (sizeof (RAM_BLOCK_IO_PRIVATE_DATA));
  if (Private == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Private->Signature = RAM_BLOCK_IO_PRIVATE_SIGNATURE;

  //
  // 2) Allocate the RAM backing store and lay down a boot sector.
  //
  Private->Storage = AllocateZeroPool (RAM_DISK_SIZE);
  if (Private->Storage == NULL) {
    FreePool (Private);
    return EFI_OUT_OF_RESOURCES;
  }
  InitializeBootSector (Private->Storage);

  //
  // 3) Describe the media. These fields are read by callers to discover the
  //    device geometry (block size, capacity, removable/read-only, etc.).
  //
  Private->Media.MediaId          = 1;
  Private->Media.RemovableMedia   = FALSE;
  Private->Media.MediaPresent     = TRUE;
  Private->Media.LogicalPartition = FALSE;
  Private->Media.ReadOnly         = FALSE;
  Private->Media.WriteCaching     = FALSE;
  Private->Media.BlockSize        = RAM_DISK_BLOCK_SIZE;
  Private->Media.IoAlign          = 0;
  Private->Media.LastBlock        = RAM_DISK_BLOCK_COUNT - 1;

  //
  // 4) Initialize the protocol interface from the template and point it at our
  //    media descriptor.
  //
  CopyMem (&Private->BlockIo, &mBlockIoTemplate, sizeof (EFI_BLOCK_IO_PROTOCOL));
  Private->BlockIo.Media = &Private->Media;

  //
  // 5) Install EFI_BLOCK_IO_PROTOCOL on a brand-new handle. After this call the
  //    device is visible to the rest of the firmware exactly like a disk found
  //    during hardware enumeration.
  //
  Private->Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Private->Handle,
                  &gEfiBlockIoProtocolGuid,
                  &Private->BlockIo,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "RamBlockIoDxe: install failed - %r\n", Status));
    FreePool (Private->Storage);
    FreePool (Private);
    return Status;
  }

  DEBUG ((
    DEBUG_INFO,
    "RamBlockIoDxe: installed BlockIo on handle %p (%u blocks x %u bytes)\n",
    Private->Handle,
    (UINT32)RAM_DISK_BLOCK_COUNT,
    (UINT32)RAM_DISK_BLOCK_SIZE
    ));

  //
  // 6) Self-test: read LBA 0 back THROUGH the installed protocol and verify the
  //    boot signature. This is the pre-boot equivalent of the firmware reading
  //    a boot sector to begin loading an OS.
  //
  Status = Private->BlockIo.ReadBlocks (
                              &Private->BlockIo,
                              Private->Media.MediaId,
                              0,                       // LBA 0
                              RAM_DISK_BLOCK_SIZE,     // one block
                              Sector
                              );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "RamBlockIoDxe: read-back failed - %r\n", Status));
  } else if ((Sector[510] == 0x55) && (Sector[511] == 0xAA)) {
    DEBUG ((
      DEBUG_INFO,
      "RamBlockIoDxe: boot sector verified (signature 0x55AA found)\n"
      ));
  } else {
    DEBUG ((DEBUG_WARN, "RamBlockIoDxe: boot signature NOT found\n"));
  }

  //
  // We intentionally leave the protocol installed for the life of the firmware
  // so other components can use the device. (A production driver would also
  // provide an unload path that uninstalls the protocol and frees memory.)
  //
  return EFI_SUCCESS;
}
