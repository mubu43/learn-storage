/** @file
  RamBlockIoDxe.h - declarations for the Stage 4 UEFI DXE block I/O driver.

  Stage 4 - The Boot Environment (UEFI & Bare-Metal)

  This driver runs in the DXE (Driver Execution Environment) phase of UEFI,
  *before any operating system exists*. It exposes a RAM-backed storage device
  through the standard EFI_BLOCK_IO_PROTOCOL so that the rest of the firmware
  (and a boot manager) can read blocks from it exactly as it would from a real
  NVMe/UFS/SATA disk discovered during pre-boot.
**/

#ifndef RAM_BLOCK_IO_DXE_H_
#define RAM_BLOCK_IO_DXE_H_

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DebugLib.h>

//
// Geometry of our emulated device.
//
#define RAM_DISK_BLOCK_SIZE   512
#define RAM_DISK_BLOCK_COUNT  2048                       // 2048 * 512 = 1 MiB
#define RAM_DISK_SIZE         (RAM_DISK_BLOCK_SIZE * RAM_DISK_BLOCK_COUNT)

//
// A signature used to sanity-check the private context recovered from the
// public EFI_BLOCK_IO_PROTOCOL pointer via CR() (Containing Record).
//
#define RAM_BLOCK_IO_PRIVATE_SIGNATURE  SIGNATURE_32 ('r', 'b', 'i', 'o')

//
// Per-device private data. The public BlockIo protocol and BlockIoMedia are
// embedded so that, given a pointer to BlockIo, we can recover the whole
// structure with the CR() macro.
//
typedef struct {
  UINT32                   Signature;
  EFI_HANDLE               Handle;       // handle the protocol is installed on
  EFI_BLOCK_IO_PROTOCOL    BlockIo;      // the protocol interface we expose
  EFI_BLOCK_IO_MEDIA       Media;        // describes the media geometry
  UINT8                    *Storage;     // the RAM backing store
} RAM_BLOCK_IO_PRIVATE_DATA;

//
// Recover the private structure from the embedded BlockIo protocol pointer.
//
#define RAM_BLOCK_IO_PRIVATE_FROM_BLOCK_IO(a) \
  CR (a, RAM_BLOCK_IO_PRIVATE_DATA, BlockIo, RAM_BLOCK_IO_PRIVATE_SIGNATURE)

//
// EFI_BLOCK_IO_PROTOCOL service prototypes (see UEFI spec section 13.9).
//
EFI_STATUS
EFIAPI
RamBlockIoReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  );

EFI_STATUS
EFIAPI
RamBlockIoReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  );

EFI_STATUS
EFIAPI
RamBlockIoWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  );

EFI_STATUS
EFIAPI
RamBlockIoFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  );

#endif // RAM_BLOCK_IO_DXE_H_
