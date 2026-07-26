/** @file
  BlockIo.c - synchronous EFI_BLOCK_IO_PROTOCOL implementation.

  These are the functions the UEFI boot manager, the FAT driver, and `map`/
  `dblk` at the shell call to move blocks to and from our virtual media. They
  are fully synchronous: the read/write has completed by the time the function
  returns EFI_SUCCESS.

  Every function recovers its private context from the public protocol pointer
  with the CR() macro, then delegates the real work (parameter validation +
  memcpy against the RAM media) to the shared RamDiskTransfer() helper so the
  sync and async paths cannot drift apart.
**/

#include "RamDiskDxe.h"

/**
  Shared transfer core used by both BlockIo and BlockIo2.

  Performs the full UEFI-spec parameter validation *in the exact required
  order* before touching memory, then copies. Doing validation centrally is
  what keeps the driver spec-compliant and memory-safe.
**/
EFI_STATUS
RamDiskTransfer (
  IN RAM_DISK_PRIVATE_DATA  *Private,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN OUT VOID               *Buffer,
  IN BOOLEAN                IsWrite
  )
{
  EFI_BLOCK_IO_MEDIA  *Media;
  UINTN               Offset;

  Media = &Private->Media;

  //
  // 1. MediaId must match the current media. A stale id means the caller cached
  //    geometry across a media change -> EFI_MEDIA_CHANGED.
  //
  if (MediaId != Media->MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  //
  // 2. Reject writes to read-only media.
  //
  if (IsWrite && Media->ReadOnly) {
    return EFI_WRITE_PROTECTED;
  }

  //
  // 3. A NULL buffer for a non-zero length is invalid.
  //
  if (Buffer == NULL && BufferSize != 0) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // 4. Zero-length request completes immediately.
  //
  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }

  //
  // 5. BufferSize must be a whole number of blocks -> EFI_BAD_BUFFER_SIZE.
  //
  if ((BufferSize % Media->BlockSize) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  //
  // 6. The request must lie entirely within the media -> EFI_INVALID_PARAMETER.
  //    This bounds check is the storage-layer defense against out-of-bounds
  //    reads/writes (an OWASP-class memory-safety bug).
  //
  {
    UINTN NumBlocks = BufferSize / Media->BlockSize;
    if (Lba > Media->LastBlock ||
        (Lba + NumBlocks - 1) > Media->LastBlock) {
      return EFI_INVALID_PARAMETER;
    }
  }

  //
  // Validated: perform the copy. This is where a real driver would kick off a
  // DMA descriptor; for RAM media it is a direct CopyMem.
  //
  Offset = (UINTN)Lba * Media->BlockSize;
  if (IsWrite) {
    CopyMem (Private->Storage + Offset, Buffer, BufferSize);
  } else {
    CopyMem (Buffer, Private->Storage + Offset, BufferSize);
  }
  return EFI_SUCCESS;
}

/**
  Reset(). No hardware to reset for RAM media; succeed immediately.
**/
EFI_STATUS
EFIAPI
RamDiskReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

/**
  ReadBlocks(). Synchronous read of whole blocks from the media.
**/
EFI_STATUS
EFIAPI
RamDiskReadBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  OUT VOID                  *Buffer
  )
{
  RAM_DISK_PRIVATE_DATA *Private = RAM_DISK_FROM_BLOCK_IO (This);
  return RamDiskTransfer (Private, MediaId, Lba, BufferSize, Buffer, FALSE);
}

/**
  WriteBlocks(). Synchronous write of whole blocks to the media.
**/
EFI_STATUS
EFIAPI
RamDiskWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  RAM_DISK_PRIVATE_DATA *Private = RAM_DISK_FROM_BLOCK_IO (This);
  return RamDiskTransfer (Private, MediaId, Lba, BufferSize, Buffer, TRUE);
}

/**
  FlushBlocks(). RAM media has no write-back cache, so nothing to flush.
**/
EFI_STATUS
EFIAPI
RamDiskFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return EFI_SUCCESS;
}
