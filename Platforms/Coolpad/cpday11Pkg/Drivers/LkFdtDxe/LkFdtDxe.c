/**
  Coolpad CPDAY11 (MediaTek MT6789) LK Live FDT Preservation & EFI_DT_FIXUP_PROTOCOL Driver.

  1. Copies stock MediaTek LK's live FDT from BootShim's handoff buffer
     (CPDAY11_LK_HANDOFF_BASE + 0x1000) into DXE memory.
  2. Installs standard EFI_DT_FIXUP_PROTOCOL (gDtFixupProtocolGuid, 4-arg ABI
     matching U-Boot / systemd-boot / systemd-stub / GRUB / Linux EFI stub)
     to merge LK's dynamic runtime state into any Linux/UKI DTB:
       - /memory (reg, mblock_info)
       - /reserved-memory (all dynamic LK mblocks, skipping stale phandles)
       - /soc/wifi@18000000 (memory-region -> fresh collision-free phandle + emi-addr)
       - /soc/consys@18002000 (emi-addr)
       - /soc/mddriver (ccci,modem_info_v2, md1_ccb_*, md_dbm_addr)
       - /soc/lk-scp, /soc/emicen, /soc/emimpu, /soc/emiisu
       - /mdproperties, /md_attr_node
       - /chosen (atag,videolfb*, atag,boot/chipid/devinfo/ufs/masp/lk-sec/pl-sec,
                  ram_console, log_store, mrdump,*) preserving caller bootargs/initrd
       - /firmware/android (compatible, mode, serialno)
  3. Loads the embedded mainline mt6789-coolpad-cpday11.dtb from FV, applies
     LkFdtFixup() to it, and installs it as gFdtTableGuid in the EFI System Table.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Guid/Fdt.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <LkHandoff.h>

#define EFI_DT_FIXUP_PROTOCOL_REVISION  0x00010000ULL
#define EFI_DT_APPLY_FIXUPS             0x00000001U
#define EFI_DT_RESERVE_MEMORY           0x00000002U
#define EFI_DT_INSTALL_TABLE            0x00000004U
#define EFI_DT_ALL                      (EFI_DT_APPLY_FIXUPS | EFI_DT_RESERVE_MEMORY | EFI_DT_INSTALL_TABLE)

#define FDT_FIXUP_HEADROOM              0x20000U  // 128 KiB for dynamic LK mblocks/tags

//
// Standard EBBR / U-Boot / systemd-stub / GRUB 4-arg EFI_DT_FIXUP_PROTOCOL GUID:
// {e617d64c-fe08-46da-f4dc-bbd5870c7300}
// (Note: MdePkg's gDtFixupProtocolGuid is a distinct 3-arg draft protocol {60ed6ba9-...})
//
STATIC CONST EFI_GUID  mEbbrDtFixupProtocolGuid = {
  0xe617d64c, 0xfe08, 0x46da, { 0xf4, 0xdc, 0xbb, 0xd5, 0x87, 0x0c, 0x73, 0x00 }
};

typedef struct _CPDAY11_DT_FIXUP_PROTOCOL       CPDAY11_DT_FIXUP_PROTOCOL;
typedef struct _CPDAY11_DT_FIXUP_3ARG_PROTOCOL  CPDAY11_DT_FIXUP_3ARG_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *CPDAY11_DT_FIXUP)(
  IN     CPDAY11_DT_FIXUP_PROTOCOL  *This,
  IN OUT VOID                       *Fdt,
  IN OUT UINTN                      *BufferSize,
  IN     UINT32                     Flags
  );

typedef
EFI_STATUS
(EFIAPI *CPDAY11_DT_FIXUP_3ARG)(
  IN     CPDAY11_DT_FIXUP_3ARG_PROTOCOL  *This,
  IN OUT VOID                            *Fdt,
  IN OUT UINTN                           *BufferSize
  );

struct _CPDAY11_DT_FIXUP_PROTOCOL {
  UINT64            Revision;
  CPDAY11_DT_FIXUP  Fixup;
};

struct _CPDAY11_DT_FIXUP_3ARG_PROTOCOL {
  UINT64                 Revision;
  CPDAY11_DT_FIXUP_3ARG  Fixup;
};

STATIC VOID    *mSavedLkFdt     = NULL;
STATIC UINT32  mSavedLkFdtSize  = 0;

STATIC
INT32
FdtPathOffsetHelper (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Path
  )
{
  CONST CHAR8  *P;
  CONST CHAR8  *Slash;
  INT32        Offset;

  if ((Fdt == NULL) || (Path == NULL) || (Path[0] != '/')) {
    return -FDT_ERR_BADPATH;
  }

  Offset = 0;
  P      = Path + 1;
  while (*P != '\0') {
    while (*P == '/') {
      P++;
    }

    if (*P == '\0') {
      break;
    }

    Slash = P;
    while ((*Slash != '\0') && (*Slash != '/')) {
      Slash++;
    }

    Offset = FdtSubnodeOffsetNameLen (Fdt, Offset, P, (INT32)(Slash - P));
    if (Offset < 0) {
      return Offset;
    }

    P = Slash;
  }

  return Offset;
}

STATIC
INT32
EnsureSubnode (
  IN VOID         *Blob,
  IN CONST CHAR8  *ParentPath,
  IN CONST CHAR8  *Name
  )
{
  INT32  Parent;
  INT32  Off;

  Parent = FdtPathOffsetHelper (Blob, ParentPath);
  if (Parent < 0) {
    return Parent;
  }

  Off = FdtSubnodeOffset (Blob, Parent, Name);
  if (Off >= 0) {
    return Off;
  }

  return FdtAddSubnode (Blob, Parent, Name);
}

STATIC
INT32
CopyPropIfPresent (
  IN CONST VOID   *Src,
  IN INT32        SrcOff,
  IN VOID         *Dst,
  IN INT32        DstOff,
  IN CONST CHAR8  *Name
  )
{
  CONST VOID  *Val;
  INT32       Len;

  Val = FdtGetProp (Src, SrcOff, Name, &Len);
  if (Val == NULL) {
    return 0;
  }

  return FdtSetProp (Dst, DstOff, Name, Val, (UINT32)Len);
}

STATIC
INT32
CopyNodePropsSkipPhandle (
  IN CONST VOID  *Src,
  IN INT32       SrcOff,
  IN VOID        *Dst,
  IN INT32       DstOff
  )
{
  INT32  Prop;

  FdtForEachPropertyOffset (Prop, Src, SrcOff) {
    CONST FDT_PROPERTY  *FdtProp;
    CONST CHAR8         *PName;
    INT32               Len;
    INT32               Ret;

    FdtProp = FdtGetPropertyByOffset (Src, Prop, &Len);
    if (FdtProp == NULL) {
      continue;
    }

    PName = FdtGetString (Src, (INT32)Fdt32ToCpu (FdtProp->NameOffset), NULL);
    if (PName == NULL) {
      continue;
    }

    if ((AsciiStrCmp (PName, "phandle") == 0) ||
        (AsciiStrCmp (PName, "linux,phandle") == 0))
    {
      continue;
    }

    Ret = FdtSetProp (Dst, DstOff, PName, FdtProp->Data, (UINT32)Len);
    if (Ret < 0) {
      return Ret;
    }
  }

  return 0;
}

STATIC
UINT32
GetNodePhandle (
  IN CONST VOID  *Fdt,
  IN INT32       NodeOffset
  )
{
  CONST UINT32  *Val;
  INT32         Len;

  Val = (CONST UINT32 *)FdtGetProp (Fdt, NodeOffset, "phandle", &Len);
  if ((Val == NULL) || (Len < 4)) {
    Val = (CONST UINT32 *)FdtGetProp (Fdt, NodeOffset, "linux,phandle", &Len);
  }

  if ((Val == NULL) || (Len < 4)) {
    return 0;
  }

  return Fdt32ToCpu (*Val);
}

STATIC
UINT32
FindMaxPhandle (
  IN CONST VOID  *Fdt
  )
{
  INT32   Offset;
  INT32   Depth;
  UINT32  MaxPh;

  MaxPh = 0;
  Depth = 0;
  for (Offset = 0; Offset >= 0; Offset = FdtNextNode (Fdt, Offset, &Depth)) {
    UINT32  Ph = GetNodePhandle (Fdt, Offset);
    if ((Ph > MaxPh) && (Ph < 0xFFFFFFFEU)) {
      MaxPh = Ph;
    }
  }

  return MaxPh;
}

STATIC
CONST CHAR8 *
FindRsvNodeNameByPhandle (
  IN CONST VOID  *Fdt,
  IN UINT32      Phandle
  )
{
  INT32  Rsv;
  INT32  Sub;

  if (Phandle == 0) {
    return NULL;
  }

  Rsv = FdtSubnodeOffset (Fdt, 0, "reserved-memory");
  if (Rsv < 0) {
    return NULL;
  }

  FdtForEachSubnode (Sub, Fdt, Rsv) {
    if (GetNodePhandle (Fdt, Sub) == Phandle) {
      return FdtGetName (Fdt, Sub, NULL);
    }
  }

  return NULL;
}

STATIC
INT32
SetPropU32 (
  IN VOID         *Blob,
  IN INT32        NodeOffset,
  IN CONST CHAR8  *Name,
  IN UINT32       Val
  )
{
  UINT32  BeVal = CpuToFdt32 (Val);

  return FdtSetProp (Blob, NodeOffset, Name, &BeVal, sizeof (BeVal));
}

STATIC
INT32
ApplyLkMergeToFdt (
  IN VOID  *Blob
  )
{
  CONST VOID  *Src;
  INT32       SrcOff;
  INT32       DstOff;
  INT32       SrcRsv;
  INT32       DstRsv;
  INT32       Sub;
  INT32       Ret;
  UINTN       Idx;
  UINTN       RsvCopied;

  STATIC CONST CHAR8 *CONST  ChosenProps[] = {
    "atag,videolfb",
    "atag,videolfb-fb_base_l",
    "atag,videolfb-fb_base_h",
    "atag,videolfb-vramSize",
    "atag,boot",
    "atag,chipid",
    "atag,devinfo",
    "atag,ufs",
    "atag,masp",
    "atag,lk-sec",
    "atag,pl-sec",
    "ram_console",
    "log_store",
    "mrdump,lk",
    "mrdump,cblock",
    "mrdump,ddr_rsv",
  };

  STATIC CONST CHAR8 *CONST  MdDriverProps[] = {
    "ccci,modem_info_v2",
    "md1_ccb_cap_gear",
    "md1_ccb_gear_list",
    "md1_ccb_gear_ver",
    "md_dbm_addr",
  };

  STATIC CONST CHAR8 *CONST  SocRuntimeNodes[] = {
    "/soc/emicen",
    "/soc/emimpu",
    "/soc/emiisu",
  };

  STATIC CONST CHAR8 *CONST  TopMdNodes[] = {
    "mdproperties",
    "md_attr_node",
  };

  Src       = mSavedLkFdt;
  RsvCopied = 0;

  if ((Src == NULL) || (FdtCheckHeader (Src) != 0)) {
    return 0;
  }

  // 1. /memory reg & LK mblock_info
  SrcOff = FdtSubnodeOffset (Src, 0, "memory");
  if (SrcOff >= 0) {
    DstOff = EnsureSubnode (Blob, "/", "memory");
    if (DstOff < 0) {
      return DstOff;
    }

    Ret = FdtSetPropString (Blob, DstOff, "device_type", "memory");
    if (Ret < 0) {
      return Ret;
    }

    Ret = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, "reg");
    if (Ret < 0) {
      return Ret;
    }

    Ret = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, "mblock_info");
    if (Ret < 0) {
      return Ret;
    }
  }

  // 2. /reserved-memory subnodes (all LK dynamic mblock regions)
  SrcRsv = FdtSubnodeOffset (Src, 0, "reserved-memory");
  if (SrcRsv >= 0) {
    DstRsv = EnsureSubnode (Blob, "/", "reserved-memory");
    if (DstRsv < 0) {
      return DstRsv;
    }

    Ret = SetPropU32 (Blob, DstRsv, "#address-cells", 2);
    if (Ret < 0) {
      return Ret;
    }

    Ret = SetPropU32 (Blob, DstRsv, "#size-cells", 2);
    if (Ret < 0) {
      return Ret;
    }

    Ret = FdtSetPropEmpty (Blob, DstRsv, "ranges");
    if (Ret < 0) {
      return Ret;
    }

    FdtForEachSubnode (Sub, Src, SrcRsv) {
      CONST CHAR8  *Name = FdtGetName (Src, Sub, NULL);
      INT32        DstSub;

      if (Name == NULL) {
        continue;
      }

      DstRsv = FdtSubnodeOffset (Blob, 0, "reserved-memory");
      if (DstRsv < 0) {
        return DstRsv;
      }

      DstSub = FdtSubnodeOffset (Blob, DstRsv, Name);
      if (DstSub < 0) {
        DstSub = FdtAddSubnode (Blob, DstRsv, Name);
      }

      if (DstSub < 0) {
        return DstSub;
      }

      Ret = CopyNodePropsSkipPhandle (Src, Sub, Blob, DstSub);
      if (Ret < 0) {
        return Ret;
      }

      RsvCopied++;
    }
  }

  // 3. /soc/wifi@18000000 memory-region (collision-free fresh phandle) & emi-addr
  SrcOff = FdtPathOffsetHelper (Src, "/soc/wifi@18000000");
  DstOff = FdtPathOffsetHelper (Blob, "/soc/wifi@18000000");
  if ((SrcOff >= 0) && (DstOff >= 0)) {
    CONST UINT32  *Mr = (CONST UINT32 *)FdtGetProp (Src, SrcOff, "memory-region", NULL);
    if (Mr != NULL) {
      UINT32       OldPh   = Fdt32ToCpu (*Mr);
      CONST CHAR8  *RsvNam = FindRsvNodeNameByPhandle (Src, OldPh);
      if (RsvNam != NULL) {
        DstRsv = FdtSubnodeOffset (Blob, 0, "reserved-memory");
        INT32  Target = (DstRsv >= 0) ? FdtSubnodeOffset (Blob, DstRsv, RsvNam) : -1;
        if (Target >= 0) {
          UINT32  NewPh = FindMaxPhandle (Blob) + 1;
          Ret = SetPropU32 (Blob, Target, "phandle", NewPh);
          if (Ret < 0) {
            return Ret;
          }

          DstOff = FdtPathOffsetHelper (Blob, "/soc/wifi@18000000");
          if (DstOff >= 0) {
            Ret = SetPropU32 (Blob, DstOff, "memory-region", NewPh);
            if (Ret < 0) {
              return Ret;
            }
          }
        }
      }
    }

    DstOff = FdtPathOffsetHelper (Blob, "/soc/wifi@18000000");
    if (DstOff >= 0) {
      Ret = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, "emi-addr");
      if (Ret < 0) {
        return Ret;
      }
    }
  }

  // 4. /soc/consys@18002000 emi-addr
  SrcOff = FdtPathOffsetHelper (Src, "/soc/consys@18002000");
  DstOff = FdtPathOffsetHelper (Blob, "/soc/consys@18002000");
  if ((SrcOff >= 0) && (DstOff >= 0)) {
    Ret = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, "emi-addr");
    if (Ret < 0) {
      return Ret;
    }
  }

  // 5. /soc/mddriver runtime modem handoff
  SrcOff = FdtPathOffsetHelper (Src, "/soc/mddriver");
  DstOff = FdtPathOffsetHelper (Blob, "/soc/mddriver");
  if ((SrcOff >= 0) && (DstOff >= 0)) {
    for (Idx = 0; Idx < ARRAY_SIZE (MdDriverProps); Idx++) {
      DstOff = FdtPathOffsetHelper (Blob, "/soc/mddriver");
      Ret    = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, MdDriverProps[Idx]);
      if (Ret < 0) {
        return Ret;
      }
    }
  }

  // 6. /soc/lk-scp and EMI runtime nodes
  SrcOff = FdtPathOffsetHelper (Src, "/soc/lk-scp");
  DstOff = FdtPathOffsetHelper (Blob, "/soc/lk-scp");
  if ((SrcOff >= 0) && (DstOff >= 0)) {
    Ret = CopyNodePropsSkipPhandle (Src, SrcOff, Blob, DstOff);
    if (Ret < 0) {
      return Ret;
    }
  }

  for (Idx = 0; Idx < ARRAY_SIZE (SocRuntimeNodes); Idx++) {
    SrcOff = FdtPathOffsetHelper (Src, SocRuntimeNodes[Idx]);
    DstOff = FdtPathOffsetHelper (Blob, SocRuntimeNodes[Idx]);
    if ((SrcOff >= 0) && (DstOff >= 0)) {
      Ret = CopyNodePropsSkipPhandle (Src, SrcOff, Blob, DstOff);
      if (Ret < 0) {
        return Ret;
      }
    }
  }

  // 6b. Top-level modem metadata nodes (/mdproperties, /md_attr_node)
  for (Idx = 0; Idx < ARRAY_SIZE (TopMdNodes); Idx++) {
    SrcOff = FdtSubnodeOffset (Src, 0, TopMdNodes[Idx]);
    if (SrcOff >= 0) {
      DstOff = EnsureSubnode (Blob, "/", TopMdNodes[Idx]);
      if (DstOff < 0) {
        return DstOff;
      }

      Ret = CopyNodePropsSkipPhandle (Src, SrcOff, Blob, DstOff);
      if (Ret < 0) {
        return Ret;
      }
    }
  }

  // 7. /chosen LK runtime tags (preserve caller bootargs & initrd)
  SrcOff = FdtSubnodeOffset (Src, 0, "chosen");
  if (SrcOff >= 0) {
    DstOff = EnsureSubnode (Blob, "/", "chosen");
    if (DstOff < 0) {
      return DstOff;
    }

    for (Idx = 0; Idx < ARRAY_SIZE (ChosenProps); Idx++) {
      DstOff = FdtSubnodeOffset (Blob, 0, "chosen");
      Ret    = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, ChosenProps[Idx]);
      if (Ret < 0) {
        return Ret;
      }
    }
  }

  // 8. /firmware/android serialno & mode
  SrcOff = FdtPathOffsetHelper (Src, "/firmware/android");
  if (SrcOff >= 0) {
    DstOff = EnsureSubnode (Blob, "/", "firmware");
    if (DstOff < 0) {
      return DstOff;
    }

    DstOff = EnsureSubnode (Blob, "/firmware", "android");
    if (DstOff < 0) {
      return DstOff;
    }

    Ret = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, "compatible");
    if (Ret < 0) {
      return Ret;
    }

    DstOff = FdtPathOffsetHelper (Blob, "/firmware/android");
    Ret    = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, "mode");
    if (Ret < 0) {
      return Ret;
    }

    DstOff = FdtPathOffsetHelper (Blob, "/firmware/android");
    Ret    = CopyPropIfPresent (Src, SrcOff, Blob, DstOff, "serialno");
    if (Ret < 0) {
      return Ret;
    }
  }

  DEBUG ((DEBUG_INFO, "LkFdtDxe: applied LK FDT fixups (%u reserved-memory nodes)\n", (UINT32)RsvCopied));
  return 0;
}

STATIC
EFI_STATUS
EFIAPI
LkDtFixup (
  IN     CPDAY11_DT_FIXUP_PROTOCOL  *This,
  IN OUT VOID                       *Fdt,
  IN OUT UINTN                      *BufferSize,
  IN     UINT32                     Flags
  )
{
  UINT32  CurSize;
  UINTN   MinSize;
  INT32   Ret;

  if ((This == NULL) || (Fdt == NULL) || (BufferSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Flags & ~EFI_DT_ALL) != 0) {
    return EFI_INVALID_PARAMETER;
  }

  if (FdtCheckHeader (Fdt) != 0) {
    return EFI_INVALID_PARAMETER;
  }

  DEBUG ((DEBUG_INFO, "LkFdtDxe: LkDtFixup(Flags=0x%x, BufSz=0x%x)\n", Flags, (UINT32)*BufferSize));

  if ((Flags & EFI_DT_APPLY_FIXUPS) != 0) {
    CurSize = FdtTotalSize (Fdt);
    MinSize = (UINTN)FdtOffsetDtStrings (Fdt) + (UINTN)FdtSizeDtStrings (Fdt) + FDT_FIXUP_HEADROOM;
    if (MinSize < (UINTN)CurSize) {
      MinSize = (UINTN)CurSize;
    }

    if (*BufferSize < MinSize) {
      *BufferSize = MinSize;
      return EFI_BUFFER_TOO_SMALL;
    }

    Ret = FdtOpenInto (Fdt, Fdt, (INT32)*BufferSize);
    if (Ret != 0) {
      return EFI_BUFFER_TOO_SMALL;
    }

    Ret = ApplyLkMergeToFdt (Fdt);
    if (Ret == -FDT_ERR_NOSPACE) {
      *BufferSize = *BufferSize + FDT_FIXUP_HEADROOM;
      return EFI_BUFFER_TOO_SMALL;
    }

    if (Ret < 0) {
      DEBUG ((DEBUG_ERROR, "LkFdtDxe: ApplyLkMergeToFdt failed (%d)\n", Ret));
      return EFI_DEVICE_ERROR;
    }

    FdtPack (Fdt);
    *BufferSize = FdtTotalSize (Fdt);
  }

  if ((Flags & EFI_DT_INSTALL_TABLE) != 0) {
    EFI_STATUS  InstStatus = gBS->InstallConfigurationTable (&gFdtTableGuid, Fdt);
    DEBUG ((DEBUG_INFO, "LkFdtDxe: InstallTable -> %r (sz=0x%x)\n", InstStatus, (UINT32)*BufferSize));
    return InstStatus;
  }

  DEBUG ((DEBUG_INFO, "LkFdtDxe: LkDtFixup OK (OutSz=0x%x)\n", (UINT32)*BufferSize));
  return EFI_SUCCESS;
}

STATIC CPDAY11_DT_FIXUP_PROTOCOL  mLkDtFixupProtocol = {
  EFI_DT_FIXUP_PROTOCOL_REVISION,
  LkDtFixup
};

STATIC
EFI_STATUS
EFIAPI
LkDtFixup3Arg (
  IN     CPDAY11_DT_FIXUP_3ARG_PROTOCOL  *This,
  IN OUT VOID                            *Fdt,
  IN OUT UINTN                           *BufferSize
  )
{
  return LkDtFixup (&mLkDtFixupProtocol, Fdt, BufferSize, EFI_DT_APPLY_FIXUPS);
}

STATIC CPDAY11_DT_FIXUP_3ARG_PROTOCOL  mLkDtFixup3ArgProtocol = {
  EFI_DT_FIXUP_PROTOCOL_REVISION,
  LkDtFixup3Arg
};

STATIC
VOID
InstallDefaultMainlineFdt (
  VOID
  )
{
  EFI_STATUS            Status;
  VOID                  *RawDtb;
  UINTN                 RawDtbSize;
  UINTN                 BufSize;
  UINTN                 Pages;
  EFI_PHYSICAL_ADDRESS  FdtAddr;
  VOID                  *FdtBuf;

  RawDtb     = NULL;
  RawDtbSize = 0;

  Status = GetSectionFromAnyFv (
             &gCpday11FdtBlobFileGuid,
             EFI_SECTION_RAW,
             0,
             &RawDtb,
             &RawDtbSize
             );
  if (EFI_ERROR (Status) || (RawDtb == NULL) || (RawDtbSize == 0)) {
    DEBUG ((DEBUG_WARN, "LkFdtDxe: embedded mainline DTB not found in FV (%r)\n", Status));
    return;
  }

  if (FdtCheckHeader (RawDtb) != 0) {
    DEBUG ((DEBUG_ERROR, "LkFdtDxe: embedded DTB header invalid\n"));
    FreePool (RawDtb);
    return;
  }

  BufSize = RawDtbSize + FDT_FIXUP_HEADROOM * 2;
  Pages   = EFI_SIZE_TO_PAGES (BufSize);
  Status  = gBS->AllocatePages (AllocateAnyPages, EfiACPIReclaimMemory, Pages, &FdtAddr);
  if (EFI_ERROR (Status)) {
    FreePool (RawDtb);
    return;
  }

  FdtBuf = (VOID *)(UINTN)FdtAddr;
  ZeroMem (FdtBuf, EFI_PAGES_TO_SIZE (Pages));
  CopyMem (FdtBuf, RawDtb, RawDtbSize);
  FreePool (RawDtb);

  BufSize = EFI_PAGES_TO_SIZE (Pages);
  Status  = LkDtFixup (
              &mLkDtFixupProtocol,
              FdtBuf,
              &BufSize,
              EFI_DT_APPLY_FIXUPS | EFI_DT_INSTALL_TABLE
              );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "LkFdtDxe: failed to install default mainline FDT (%r)\n", Status));
    gBS->FreePages (FdtAddr, Pages);
    return;
  }

  DEBUG ((DEBUG_INFO, "LkFdtDxe: installed patched mainline FDT @ 0x%llx (%u bytes)\n", FdtAddr, (UINT32)BufSize));
}

EFI_STATUS
EFIAPI
LkFdtDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  CONST CPDAY11_LK_HANDOFF_HEADER  *Hdr;
  CONST VOID                       *SrcFdt;
  EFI_STATUS                       Status;
  EFI_HANDLE                       Handle;

  Hdr = (CONST CPDAY11_LK_HANDOFF_HEADER *)(UINTN)CPDAY11_LK_HANDOFF_BASE;
  if ((Hdr->Magic == CPDAY11_LK_HANDOFF_MAGIC) &&
      (Hdr->FdtSize > 0) &&
      (Hdr->FdtSize <= CPDAY11_LK_HANDOFF_MAX_FDT))
  {
    SrcFdt = (CONST VOID *)(UINTN)(CPDAY11_LK_HANDOFF_BASE + CPDAY11_LK_HANDOFF_FDT_OFF);
    if (FdtCheckHeader (SrcFdt) == 0) {
      mSavedLkFdt = AllocateCopyPool ((UINTN)Hdr->FdtSize, SrcFdt);
      if (mSavedLkFdt != NULL) {
        mSavedLkFdtSize = (UINT32)Hdr->FdtSize;
        DEBUG ((
          DEBUG_INFO,
          "LkFdtDxe: preserved LK FDT (%u bytes, orig x0=0x%llx, EL%llu)\n",
          mSavedLkFdtSize,
          Hdr->OrigX0,
          Hdr->EntryEl
          ));
      }
    }
  } else {
    DEBUG ((DEBUG_WARN, "LkFdtDxe: no BootShim LK FDT handoff found\n"));
  }

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &mEbbrDtFixupProtocolGuid,
                  &mLkDtFixupProtocol,
                  &gDtFixupProtocolGuid,
                  &mLkDtFixup3ArgProtocol,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "LkFdtDxe: failed to install EFI_DT_FIXUP_PROTOCOL (%r)\n", Status));
    return Status;
  }

  InstallDefaultMainlineFdt ();
  return EFI_SUCCESS;
}
