/** @file
  BlockIo2.c - asynchronous EFI_BLOCK_IO2_PROTOCOL implementation.

  EFI_BLOCK_IO2_PROTOCOL is the non-blocking sibling of EFI_BLOCK_IO_PROTOCOL.
  Its Read/Write take an EFI_BLOCK_IO2_TOKEN:

      typedef struct {
        EFI_EVENT   Event;          // caller's completion event (may be NULL)
        EFI_STATUS  TransactionStatus;
      } EFI_BLOCK_IO2_TOKEN;

  Contract:
    * If Token or Token->Event is NULL, the call behaves synchronously and the
      function's return value is the result.
    * Otherwise the function must return quickly (ideally EFI_SUCCESS meaning
      "queued"), and *later* signal Token->Event after storing the final result
      in Token->TransactionStatus.

  A real controller queues a DMA descriptor and signals the event from its
  interrupt/notify callback. Our RAM media completes instantly, so we do the
  copy immediately and then signal the event to *model* async completion while
  still honoring the exact protocol contract (return fast, signal later). This
  is the same shape a hardware driver uses; only the "when does the data land"
  differs.
**/

#include "RamDiskDxe.h"

/**
  Complete a token: publish the transaction result, then signal the caller's
  event so its notification function runs at the caller's TPL.
**/
STATIC
VOID
RamDiskSignalToken (
  IN EFI_BLOCK_IO2_TOKEN  *Token,
  IN EFI_STATUS           Status
  )
{
  if (Token != NULL && Token->Event != NULL) {
    Token->TransactionStatus = Status;
    gBS->SignalEvent (Token->Event);
  }
}

/**
  ResetEx(). Nothing to reset for RAM media.
**/
EFI_STATUS
EFIAPI
RamDiskResetEx (
  IN EFI_BLOCK_IO2_PROTOCOL  *This,
  IN BOOLEAN                 ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

/**
  ReadBlocksEx(). Asynchronous read.
**/
EFI_STATUS
EFIAPI
RamDiskReadBlocksEx (
  IN EFI_BLOCK_IO2_PROTOCOL  *This,
  IN UINT32                  MediaId,
  IN EFI_LBA                 Lba,
  IN OUT EFI_BLOCK_IO2_TOKEN *Token,
  IN UINTN                   BufferSize,
  OUT VOID                   *Buffer
  )
{
  RAM_DISK_PRIVATE_DATA *Private = RAM_DISK_FROM_BLOCK_IO2 (This);
  EFI_STATUS            Status;

  //
  // Perform the (instant) transfer up front. On real hardware this would be
  // "queue the descriptor"; the data would land later.
  //
  Status = RamDiskTransfer (Private, MediaId, Lba, BufferSize, Buffer, FALSE);

  //
  // Async path: if the caller supplied an event, report the result through the
  // token/event and return EFI_SUCCESS to mean "accepted/queued". Sync path:
  // no event -> just return the status directly.
  //
  if (Token != NULL && Token->Event != NULL) {
    RamDiskSignalToken (Token, Status);
    return EFI_SUCCESS;
  }
  return Status;
}

/**
  WriteBlocksEx(). Asynchronous write.
**/
EFI_STATUS
EFIAPI
RamDiskWriteBlocksEx (
  IN EFI_BLOCK_IO2_PROTOCOL  *This,
  IN UINT32                  MediaId,
  IN EFI_LBA                 Lba,
  IN OUT EFI_BLOCK_IO2_TOKEN *Token,
  IN UINTN                   BufferSize,
  IN VOID                    *Buffer
  )
{
  RAM_DISK_PRIVATE_DATA *Private = RAM_DISK_FROM_BLOCK_IO2 (This);
  EFI_STATUS            Status;

  Status = RamDiskTransfer (Private, MediaId, Lba, BufferSize, Buffer, TRUE);

  if (Token != NULL && Token->Event != NULL) {
    RamDiskSignalToken (Token, Status);
    return EFI_SUCCESS;
  }
  return Status;
}

/**
  FlushBlocksEx(). No cache to flush; signal completion immediately if async.
**/
EFI_STATUS
EFIAPI
RamDiskFlushBlocksEx (
  IN EFI_BLOCK_IO2_PROTOCOL  *This,
  IN OUT EFI_BLOCK_IO2_TOKEN *Token
  )
{
  if (Token != NULL && Token->Event != NULL) {
    RamDiskSignalToken (Token, EFI_SUCCESS);
    return EFI_SUCCESS;
  }
  return EFI_SUCCESS;
}
