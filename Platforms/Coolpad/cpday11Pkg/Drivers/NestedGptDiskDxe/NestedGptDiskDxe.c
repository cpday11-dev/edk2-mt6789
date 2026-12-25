/**
  Nested GPT Virtual Disk Driver (for Android UFS `super` nested GPT / Duranium ESP).

  EDK2 PartitionDxe skips handles with LogicalPartition == TRUE. When a logical
  partition (such as Android `super` on UFS LUN2) itself contains a valid nested
  GPT (Protective MBR at LBA 0 + "EFI PART" GPT header at LBA 1), this driver
  exposes a virtual physical disk handle (LogicalPartition == FALSE) forwarding
  block I/O to the parent partition, enabling standard DiskIoDxe + PartitionDxe +
  FatDxe + BdsDxe to auto-discover and boot the nested ESP (/EFI/BOOT/BOOTAA64.EFI).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <IndustryStandard/Mbr.h>

#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/DiskIo.h>

#define NESTED_GPT_SIGNATURE       SIGNATURE_32 ('N', 'G', 'P', 'T')
#define GPT_HEADER_SIGNATURE_VAL   0x5452415020494645ULL  // "EFI PART"

typedef struct {
  UINT32                    Signature;
  EFI_HANDLE                ParentHandle;
  EFI_HANDLE                ChildHandle;
  EFI_BLOCK_IO_PROTOCOL     *ParentBlockIo;
  EFI_BLOCK_IO_MEDIA        Media;
  EFI_BLOCK_IO_PROTOCOL     BlockIo;
  EFI_DEVICE_PATH_PROTOCOL  *ChildDevicePath;
} NESTED_GPT_DISK_DEV;

#define NESTED_GPT_DEV_FROM_BLKIO(a) \
  CR ((a), NESTED_GPT_DISK_DEV, BlockIo, NESTED_GPT_SIGNATURE)

// {C4B7E912-8D3A-4F61-B205-7A9C3E1D4F88}
STATIC CONST EFI_GUID  mNestedGptVendorGuid = {
  0xC4B7E912, 0x8D3A, 0x4F61, { 0xB2, 0x05, 0x7A, 0x9C, 0x3E, 0x1D, 0x4F, 0x88 }
};

STATIC
EFI_STATUS
EFIAPI
NestedGptReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  NESTED_GPT_DISK_DEV  *Dev = NESTED_GPT_DEV_FROM_BLKIO (This);

  return Dev->ParentBlockIo->Reset (Dev->ParentBlockIo, ExtendedVerification);
}

STATIC
EFI_STATUS
EFIAPI
NestedGptReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  )
{
  NESTED_GPT_DISK_DEV  *Dev = NESTED_GPT_DEV_FROM_BLKIO (This);

  if (MediaId != Dev->Media.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  return Dev->ParentBlockIo->ReadBlocks (
                               Dev->ParentBlockIo,
                               Dev->ParentBlockIo->Media->MediaId,
                               Lba,
                               BufferSize,
                               Buffer
                               );
}

STATIC
EFI_STATUS
EFIAPI
NestedGptWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  NESTED_GPT_DISK_DEV  *Dev = NESTED_GPT_DEV_FROM_BLKIO (This);

  if (MediaId != Dev->Media.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  return Dev->ParentBlockIo->WriteBlocks (
                               Dev->ParentBlockIo,
                               Dev->ParentBlockIo->Media->MediaId,
                               Lba,
                               BufferSize,
                               Buffer
                               );
}

STATIC
EFI_STATUS
EFIAPI
NestedGptFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  NESTED_GPT_DISK_DEV  *Dev = NESTED_GPT_DEV_FROM_BLKIO (This);

  return Dev->ParentBlockIo->FlushBlocks (Dev->ParentBlockIo);
}

STATIC
BOOLEAN
HasNestedGptVendorNode (
  IN EFI_DEVICE_PATH_PROTOCOL  *DevicePath
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Node;

  for (Node = DevicePath; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    if ((DevicePathType (Node) == HARDWARE_DEVICE_PATH) &&
        (DevicePathSubType (Node) == HW_VENDOR_DP) &&
        (DevicePathNodeLength (Node) >= sizeof (VENDOR_DEVICE_PATH)))
    {
      VENDOR_DEVICE_PATH  *Vendor = (VENDOR_DEVICE_PATH *)Node;
      if (CompareGuid (&Vendor->Guid, &mNestedGptVendorGuid)) {
        return TRUE;
      }
    }
  }

  return FALSE;
}

STATIC
BOOLEAN
ProbeNestedGpt (
  IN EFI_BLOCK_IO_PROTOCOL  *BlockIo
  )
{
  UINT32                      BlockSize;
  VOID                        *Buf;
  EFI_STATUS                  Status;
  MASTER_BOOT_RECORD          *Mbr;
  EFI_PARTITION_TABLE_HEADER  *GptHdr;
  BOOLEAN                     HasPmbr;
  UINTN                       Idx;

  if ((BlockIo == NULL) || (BlockIo->Media == NULL)) {
    return FALSE;
  }

  if (!BlockIo->Media->MediaPresent || !BlockIo->Media->LogicalPartition) {
    return FALSE;
  }

  BlockSize = BlockIo->Media->BlockSize;
  if ((BlockSize < 512) || (BlockSize > 65536) || (BlockIo->Media->LastBlock < 34)) {
    return FALSE;
  }

  Buf = AllocatePool (BlockSize * 2);
  if (Buf == NULL) {
    return FALSE;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 0, BlockSize * 2, Buf);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return FALSE;
  }

  Mbr     = (MASTER_BOOT_RECORD *)Buf;
  HasPmbr = FALSE;
  if (Mbr->UniqueMbrSignature[0] || TRUE) {
    UINT16  Sig = *(UINT16 *)((UINT8 *)Buf + 510);
    if (Sig == MBR_SIGNATURE) {
      for (Idx = 0; Idx < MAX_MBR_PARTITIONS; Idx++) {
        if (Mbr->Partition[Idx].OSIndicator == PMBR_GPT_PARTITION) {
          HasPmbr = TRUE;
          break;
        }
      }
    }
  }

  GptHdr = (EFI_PARTITION_TABLE_HEADER *)((UINT8 *)Buf + BlockSize);
  if (HasPmbr && (GptHdr->Header.Signature == GPT_HEADER_SIGNATURE_VAL)) {
    FreePool (Buf);
    return TRUE;
  }

  FreePool (Buf);
  return FALSE;
}

STATIC
EFI_STATUS
EFIAPI
NestedGptSupported (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   ControllerHandle,
  IN EFI_DEVICE_PATH_PROTOCOL     *RemainingDevicePath OPTIONAL
  )
{
  EFI_STATUS                Status;
  EFI_BLOCK_IO_PROTOCOL     *BlockIo;
  EFI_DISK_IO_PROTOCOL      *DiskIo;
  EFI_DEVICE_PATH_PROTOCOL  *DevicePath;

  Status = gBS->OpenProtocol (
                  ControllerHandle,
                  &gEfiDevicePathProtocolGuid,
                  (VOID **)&DevicePath,
                  This->DriverBindingHandle,
                  ControllerHandle,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Prevent infinite recursion on children of our own virtual disk
  if (HasNestedGptVendorNode (DevicePath)) {
    return EFI_UNSUPPORTED;
  }

  // Require logical partition BlockIo (non-exclusive; DiskIoDxe holds BlockIo BY_DRIVER)
  Status = gBS->OpenProtocol (
                  ControllerHandle,
                  &gEfiBlockIoProtocolGuid,
                  (VOID **)&BlockIo,
                  This->DriverBindingHandle,
                  ControllerHandle,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((BlockIo->Media == NULL) || !BlockIo->Media->MediaPresent || !BlockIo->Media->LogicalPartition) {
    return EFI_UNSUPPORTED;
  }

  // Bind exclusively to DiskIo (same layer as PartitionDxe/FatDxe, lower priority 0x08
  // so FatDxe claims regular FAT partitions first).
  Status = gBS->OpenProtocol (
                  ControllerHandle,
                  &gEfiDiskIoProtocolGuid,
                  (VOID **)&DiskIo,
                  This->DriverBindingHandle,
                  ControllerHandle,
                  EFI_OPEN_PROTOCOL_BY_DRIVER
                  );
  if (Status == EFI_ALREADY_STARTED) {
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  gBS->CloseProtocol (
         ControllerHandle,
         &gEfiDiskIoProtocolGuid,
         This->DriverBindingHandle,
         ControllerHandle
         );

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
NestedGptStart (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   ControllerHandle,
  IN EFI_DEVICE_PATH_PROTOCOL     *RemainingDevicePath OPTIONAL
  )
{
  EFI_STATUS                Status;
  EFI_BLOCK_IO_PROTOCOL     *BlockIo;
  EFI_DISK_IO_PROTOCOL      *DiskIo;
  EFI_DEVICE_PATH_PROTOCOL  *ParentDp;
  NESTED_GPT_DISK_DEV       *Dev;
  VENDOR_DEVICE_PATH        VendorNode;

  Status = gBS->OpenProtocol (
                  ControllerHandle,
                  &gEfiDiskIoProtocolGuid,
                  (VOID **)&DiskIo,
                  This->DriverBindingHandle,
                  ControllerHandle,
                  EFI_OPEN_PROTOCOL_BY_DRIVER
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->OpenProtocol (
                  ControllerHandle,
                  &gEfiBlockIoProtocolGuid,
                  (VOID **)&BlockIo,
                  This->DriverBindingHandle,
                  ControllerHandle,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  if (EFI_ERROR (Status) || !ProbeNestedGpt (BlockIo)) {
    gBS->CloseProtocol (
           ControllerHandle,
           &gEfiDiskIoProtocolGuid,
           This->DriverBindingHandle,
           ControllerHandle
           );
    return EFI_ERROR (Status) ? Status : EFI_UNSUPPORTED;
  }

  Status = gBS->OpenProtocol (
                  ControllerHandle,
                  &gEfiDevicePathProtocolGuid,
                  (VOID **)&ParentDp,
                  This->DriverBindingHandle,
                  ControllerHandle,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  if (EFI_ERROR (Status)) {
    gBS->CloseProtocol (
           ControllerHandle,
           &gEfiDiskIoProtocolGuid,
           This->DriverBindingHandle,
           ControllerHandle
           );
    return Status;
  }

  Dev = AllocateZeroPool (sizeof (NESTED_GPT_DISK_DEV));
  if (Dev == NULL) {
    gBS->CloseProtocol (
           ControllerHandle,
           &gEfiDiskIoProtocolGuid,
           This->DriverBindingHandle,
           ControllerHandle
           );
    return EFI_OUT_OF_RESOURCES;
  }

  Dev->Signature     = NESTED_GPT_SIGNATURE;
  Dev->ParentHandle  = ControllerHandle;
  Dev->ParentBlockIo = BlockIo;
  CopyMem (&Dev->Media, BlockIo->Media, sizeof (EFI_BLOCK_IO_MEDIA));
  Dev->Media.LogicalPartition = FALSE;

  Dev->BlockIo.Revision    = EFI_BLOCK_IO_PROTOCOL_REVISION;
  Dev->BlockIo.Media       = &Dev->Media;
  Dev->BlockIo.Reset       = NestedGptReset;
  Dev->BlockIo.ReadBlocks  = NestedGptReadBlocks;
  Dev->BlockIo.WriteBlocks = NestedGptWriteBlocks;
  Dev->BlockIo.FlushBlocks = NestedGptFlushBlocks;

  VendorNode.Header.Type    = HARDWARE_DEVICE_PATH;
  VendorNode.Header.SubType = HW_VENDOR_DP;
  SetDevicePathNodeLength (&VendorNode.Header, sizeof (VENDOR_DEVICE_PATH));
  CopyGuid (&VendorNode.Guid, &mNestedGptVendorGuid);

  Dev->ChildDevicePath = AppendDevicePathNode (ParentDp, &VendorNode.Header);
  if (Dev->ChildDevicePath == NULL) {
    FreePool (Dev);
    gBS->CloseProtocol (
           ControllerHandle,
           &gEfiDiskIoProtocolGuid,
           This->DriverBindingHandle,
           ControllerHandle
           );
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Dev->ChildHandle,
                  &gEfiDevicePathProtocolGuid,
                  Dev->ChildDevicePath,
                  &gEfiBlockIoProtocolGuid,
                  &Dev->BlockIo,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    FreePool (Dev->ChildDevicePath);
    FreePool (Dev);
    gBS->CloseProtocol (
           ControllerHandle,
           &gEfiDiskIoProtocolGuid,
           This->DriverBindingHandle,
           ControllerHandle
           );
    return Status;
  }

  gBS->OpenProtocol (
         ControllerHandle,
         &gEfiDiskIoProtocolGuid,
         (VOID **)&DiskIo,
         This->DriverBindingHandle,
         Dev->ChildHandle,
         EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER
         );

  DEBUG ((DEBUG_WARN, "NestedGptDiskDxe: exposed virtual disk (blksz=%u, lastLba=0x%llx)\n", Dev->Media.BlockSize, Dev->Media.LastBlock));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
NestedGptStop (
  IN EFI_DRIVER_BINDING_PROTOCOL  *This,
  IN EFI_HANDLE                   ControllerHandle,
  IN UINTN                        NumberOfChildren,
  IN EFI_HANDLE                   *ChildHandleBuffer OPTIONAL
  )
{
  UINTN                  Idx;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  NESTED_GPT_DISK_DEV    *Dev;
  EFI_STATUS             Status;

  if (NumberOfChildren == 0) {
    gBS->CloseProtocol (
           ControllerHandle,
           &gEfiDiskIoProtocolGuid,
           This->DriverBindingHandle,
           ControllerHandle
           );
    return EFI_SUCCESS;
  }

  for (Idx = 0; Idx < NumberOfChildren; Idx++) {
    Status = gBS->OpenProtocol (
                    ChildHandleBuffer[Idx],
                    &gEfiBlockIoProtocolGuid,
                    (VOID **)&BlockIo,
                    This->DriverBindingHandle,
                    ControllerHandle,
                    EFI_OPEN_PROTOCOL_GET_PROTOCOL
                    );
    if (EFI_ERROR (Status)) {
      continue;
    }

    Dev = NESTED_GPT_DEV_FROM_BLKIO (BlockIo);
    gBS->CloseProtocol (
           ControllerHandle,
           &gEfiDiskIoProtocolGuid,
           This->DriverBindingHandle,
           ChildHandleBuffer[Idx]
           );
    gBS->UninstallMultipleProtocolInterfaces (
           ChildHandleBuffer[Idx],
           &gEfiDevicePathProtocolGuid,
           Dev->ChildDevicePath,
           &gEfiBlockIoProtocolGuid,
           &Dev->BlockIo,
           NULL
           );
    FreePool (Dev->ChildDevicePath);
    FreePool (Dev);
  }

  return EFI_SUCCESS;
}

STATIC EFI_DRIVER_BINDING_PROTOCOL  mNestedGptDriverBinding = {
  NestedGptSupported,
  NestedGptStart,
  NestedGptStop,
  0x08,  // Lower priority than FatDxe (0x0A) so normal FAT partitions bind directly first
  NULL,
  NULL
};

EFI_STATUS
EFIAPI
NestedGptDiskDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  return EfiLibInstallDriverBinding (ImageHandle, SystemTable, &mNestedGptDriverBinding, ImageHandle);
}
