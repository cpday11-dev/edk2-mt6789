/**
  Coolpad CPDAY11 (MediaTek MT6789 / Helio G99) Dynamic Memory Map Library.

  Parses stock MediaTek LK's live FDT copied by BootShim at CPDAY11_LK_HANDOFF_BASE
  to discover the exact runtime videolfb framebuffer and every /reserved-memory
  mblock region (BL31, TEE, MD1, CONNSYS, Wi-Fi DMA, SCP, SSPM, MCUPM, pstore,
  crypto_hw, dramc-rk0/1, etc.), mapping no-map regions as HobOnlyNoCacheSetting
  so EMI-MPU protected regions are never speculatively prefetched while still
  being excluded from DXE/RamManager allocation.

  Falls back to the live-verified 28-mblock CPDAY11 hardware table if no LK FDT
  is present.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryMapLib.h>

#include <LkHandoff.h>

#define ALIGN_DN_4K(x)  ((x) & ~0xFFFULL)
#define ALIGN_UP_4K(x)  (((x) + 0xFFFULL) & ~0xFFFULL)

typedef struct {
  UINT64   Start;
  UINT64   End;
  BOOLEAN  NoMap;
  CHAR8    Name[MAX_MEMORY_REGION_NAME_LENGTH];
} RSV_RANGE;

//
// Base static MMIO + UEFI working regions (non-overlapping, clean window 0x52000000..0x5A640000)
//
STATIC CONST EFI_MEMORY_REGION_DESCRIPTOR  mBaseRegions[] = {
  // MT6789 Register Regions
  {"GIC Distributor",    0x0C000000, 0x00040000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"GIC Redistributors", 0x0C040000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Top Ck Gen",         0x10000000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Infra Cfg AO",       0x10001000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Pinctrl",            0x10005000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"WatchDog Timer",     0x10007000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"AP Mixed",           0x1000C000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Keypad",             0x10010000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"SysTimer",           0x10017000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"PMIC Wrapper",       0x10026000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"EMI",                0x10219000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"UART0",              0x11002000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"USB MUSB",           0x11200000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"UFS HCI",            0x11270000, 0x00003000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"UFS PHY",            0x11FA0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Display OVL",        0x14005000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},

  // UEFI Working DDR Regions (inside clean 0x50F00000..0x7F000000 window)
  {"UEFI FD",            0x52000000, 0x00400000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"UEFI Stack",         0x52400000, 0x00040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"LK FDT Handoff",     0x52440000, 0x00200000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"DXE Heap",           0x52640000, 0x08000000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK},
};

//
// Fallback reserved regions matching live_lk_fdt.dts from Coolpad CPDAY11 (12 GiB)
//
STATIC CONST RSV_RANGE  mFallbackReserved[] = {
  { 0x048080000ULL, 0x048090000ULL, TRUE,  "aee_debug_kinfo"       },
  { 0x048090000ULL, 0x048170000ULL, TRUE,  "pstore"                },
  { 0x048170000ULL, 0x048180000ULL, TRUE,  "minirdump"             },
  { 0x048200000ULL, 0x048400000ULL, TRUE,  "BL31-reserved"         },
  { 0x048410000ULL, 0x048420000ULL, TRUE,  "crypto_hw"             },
  { 0x050700000ULL, 0x050F00000ULL, FALSE, "aee_lk"                },
  { 0x07F000000ULL, 0x07F500000ULL, TRUE,  "consys_emi_reserved"   },
  { 0x07FEB0000ULL, 0x07FFB0000ULL, TRUE,  "MCUPM-reserved"        },
  { 0x07FFB0000ULL, 0x07FFF0000ULL, FALSE, "log_store"             },
  { 0x07FFF0000ULL, 0x080000000ULL, TRUE,  "emi_mbist_buf"         },
  { 0x08C000000ULL, 0x08D6A0000ULL, TRUE,  "ap_md_c_smem"          },
  { 0x08E000000ULL, 0x08EE20000ULL, TRUE,  "ap_md_nc_smem"         },
  { 0x08F000000ULL, 0x08F6B0000ULL, TRUE,  "scp_share"             },
  { 0x09FE70000ULL, 0x09FFF0000ULL, TRUE,  "SSPM-reserved"         },
  { 0x09FFF0000ULL, 0x0A0000000ULL, TRUE,  "SPM-reserved"          },
  { 0x0BE000000ULL, 0x0BE600000ULL, TRUE,  "wifi_dma_pool"         },
  { 0x0BF200000ULL, 0x0BF420000ULL, TRUE,  "SCP-reserved"          },
  { 0x0BF5F0000ULL, 0x0BF600000ULL, TRUE,  "ccci_tag_mem"          },
  { 0x0BF600000ULL, 0x0BFE00000ULL, TRUE,  "tee-secmem"            },
  { 0x0BFE00000ULL, 0x0C0000000ULL, TRUE,  "atf-log-reserved"      },
  { 0x0DE000000ULL, 0x0DF410000ULL, TRUE,  "md_mem_usage_0"        },
  { 0x0DFC00000ULL, 0x0E0030000ULL, TRUE,  "md_mem_usage_1"        },
  { 0x0E0800000ULL, 0x0E3450000ULL, TRUE,  "md_mem_usage_2"        },
  { 0x0E5200000ULL, 0x0E6000000ULL, TRUE,  "md_mem_usage_3"        },
  { 0x0FF000000ULL, 0x0FF100000ULL, TRUE,  "dfdmcu_dump"           },
  { 0x1BFFF0000ULL, 0x1C0000000ULL, TRUE,  "dramc-rk0"             },
  { 0x33FFF0000ULL, 0x340000000ULL, TRUE,  "dramc-rk1"             },
};

STATIC EFI_MEMORY_REGION_DESCRIPTOR  mDynamicMemoryMap[MAX_ARM_MEMORY_REGION_DESCRIPTOR_COUNT];
STATIC UINT8                         mDynamicMemoryMapCount = 0;
STATIC BOOLEAN                       mMemoryMapInitialized  = FALSE;

STATIC
BOOLEAN
ReadRegU64Pair (
  IN  CONST VOID  *Fdt,
  IN  INT32       NodeOffset,
  OUT UINT64      *Addr,
  OUT UINT64      *Size
  )
{
  CONST UINT32  *Reg;
  INT32         Len;

  Reg = (CONST UINT32 *)FdtGetProp (Fdt, NodeOffset, "reg", &Len);
  if ((Reg == NULL) || (Len < 16)) {
    return FALSE;
  }

  *Addr = (((UINT64)Fdt32ToCpu (Reg[0])) << 32) | (UINT64)Fdt32ToCpu (Reg[1]);
  *Size = (((UINT64)Fdt32ToCpu (Reg[2])) << 32) | (UINT64)Fdt32ToCpu (Reg[3]);
  return (*Size > 0);
}

STATIC
CONST VOID *
GetSavedLkFdt (
  VOID
  )
{
  CONST CPDAY11_LK_HANDOFF_HEADER  *Hdr;
  CONST VOID                       *Fdt;

  Hdr = (CONST CPDAY11_LK_HANDOFF_HEADER *)(UINTN)CPDAY11_LK_HANDOFF_BASE;
  if ((Hdr->Magic != CPDAY11_LK_HANDOFF_MAGIC) ||
      (Hdr->FdtSize == 0) ||
      (Hdr->FdtSize > CPDAY11_LK_HANDOFF_MAX_FDT))
  {
    return NULL;
  }

  Fdt = (CONST VOID *)(UINTN)(CPDAY11_LK_HANDOFF_BASE + CPDAY11_LK_HANDOFF_FDT_OFF);
  if (FdtCheckHeader (Fdt) != 0) {
    return NULL;
  }

  return Fdt;
}

STATIC
VOID
ParseVideolfbFromFdt (
  IN  CONST VOID  *Fdt,
  OUT UINT64      *FbBase,
  OUT UINT64      *FbSize
  )
{
  INT32         Chosen;
  INT32         Rsv;
  INT32         Sub;
  INT32         Len;
  CONST UINT32  *Lo;
  CONST UINT32  *Hi;
  CONST UINT32  *Vsz;
  UINT64        Base;
  UINT64        Size;

  Base = 0;
  Size = 0;

  Chosen = FdtSubnodeOffset (Fdt, 0, "chosen");
  if (Chosen >= 0) {
    Lo  = (CONST UINT32 *)FdtGetProp (Fdt, Chosen, "atag,videolfb-fb_base_l", &Len);
    Hi  = (CONST UINT32 *)FdtGetProp (Fdt, Chosen, "atag,videolfb-fb_base_h", &Len);
    Vsz = (CONST UINT32 *)FdtGetProp (Fdt, Chosen, "atag,videolfb-vramSize", &Len);
    if (Lo != NULL) {
      Base = (UINT64)Fdt32ToCpu (*Lo);
      if (Hi != NULL) {
        Base |= ((UINT64)Fdt32ToCpu (*Hi)) << 32;
      }
    }

    if (Vsz != NULL) {
      Size = (UINT64)Fdt32ToCpu (*Vsz);
    }
  }

  Rsv = FdtSubnodeOffset (Fdt, 0, "reserved-memory");
  if (Rsv >= 0) {
    FdtForEachSubnode (Sub, Fdt, Rsv) {
      CONST CHAR8  *Compat;
      UINT64       A;
      UINT64       S;

      Compat = (CONST CHAR8 *)FdtGetProp (Fdt, Sub, "compatible", NULL);
      if ((Compat != NULL) && (AsciiStrCmp (Compat, "mediatek,framebuffer") == 0)) {
        if (ReadRegU64Pair (Fdt, Sub, &A, &S)) {
          if (Base == 0) {
            Base = A;
          }

          if (S > Size) {
            Size = S;
          }
        }

        break;
      }
    }
  }

  if ((Base != 0) && (Size != 0)) {
    *FbBase = ALIGN_DN_4K (Base);
    *FbSize = ALIGN_UP_4K ((Base - *FbBase) + Size);
  } else {
    *FbBase = CPDAY11_DEFAULT_FB_BASE;
    *FbSize = CPDAY11_DEFAULT_FB_SIZE;
  }
}

STATIC
VOID
CopyTruncatedName (
  OUT CHAR8        *Dst,
  IN  CONST CHAR8  *Src
  )
{
  UINTN  Idx;

  ZeroMem (Dst, MAX_MEMORY_REGION_NAME_LENGTH);
  if (Src == NULL) {
    AsciiStrCpyS (Dst, MAX_MEMORY_REGION_NAME_LENGTH, "mblock");
    return;
  }

  for (Idx = 0; (Idx < MAX_MEMORY_REGION_NAME_LENGTH - 1) && (Src[Idx] != '\0'); Idx++) {
    Dst[Idx] = Src[Idx];
  }

  Dst[Idx] = '\0';
}

STATIC
VOID
SortAndMergeRanges (
  IN OUT RSV_RANGE  *Ranges,
  IN OUT UINTN      *Count
  )
{
  UINTN      I;
  UINTN      J;
  UINTN      Out;
  RSV_RANGE  Key;

  for (I = 1; I < *Count; I++) {
    Key = Ranges[I];
    J   = I;
    while ((J > 0) && (Ranges[J - 1].Start > Key.Start)) {
      Ranges[J] = Ranges[J - 1];
      J--;
    }

    Ranges[J] = Key;
  }

  if (*Count <= 1) {
    return;
  }

  Out = 0;
  for (I = 1; I < *Count; I++) {
    if (Ranges[I].Start < Ranges[Out].End) {
      if (Ranges[I].End > Ranges[Out].End) {
        Ranges[Out].End = Ranges[I].End;
      }

      Ranges[Out].NoMap = Ranges[Out].NoMap || Ranges[I].NoMap;
    } else {
      Out++;
      Ranges[Out] = Ranges[I];
    }
  }

  *Count = Out + 1;
}

STATIC
BOOLEAN
RangeOverlaps (
  IN UINT64  StartA,
  IN UINT64  EndA,
  IN UINT64  StartB,
  IN UINT64  EndB
  )
{
  return (StartA < EndB) && (StartB < EndA);
}

STATIC
VOID
InitDynamicMemoryMap (
  VOID
  )
{
  CONST VOID  *Fdt;
  UINT64      FbBase;
  UINT64      FbSize;
  UINT64      FbEnd;
  UINT64      UefiWinStart;
  UINT64      UefiWinEnd;
  RSV_RANGE   Rsv[64];
  UINTN       RsvCount;
  UINTN       Idx;
  UINT8       OutIdx;

  FbBase       = CPDAY11_DEFAULT_FB_BASE;
  FbSize       = CPDAY11_DEFAULT_FB_SIZE;
  UefiWinStart = 0x52000000ULL;
  UefiWinEnd   = 0x5A640000ULL;
  RsvCount     = 0;

  Fdt = GetSavedLkFdt ();
  if (Fdt != NULL) {
    INT32  RsvOff;
    INT32  Sub;

    ParseVideolfbFromFdt (Fdt, &FbBase, &FbSize);
    FbEnd = FbBase + FbSize;

    RsvOff = FdtSubnodeOffset (Fdt, 0, "reserved-memory");
    if (RsvOff >= 0) {
      FdtForEachSubnode (Sub, Fdt, RsvOff) {
        UINT64       A;
        UINT64       S;
        UINT64       Start;
        UINT64       End;
        CONST CHAR8  *Compat;
        CONST CHAR8  *NodeName;

        if (RsvCount >= ARRAY_SIZE (Rsv)) {
          break;
        }

        if (!ReadRegU64Pair (Fdt, Sub, &A, &S)) {
          continue;
        }

        Start = ALIGN_DN_4K (A);
        End   = ALIGN_UP_4K (A + S);
        if (End <= Start) {
          continue;
        }

        Compat = (CONST CHAR8 *)FdtGetProp (Fdt, Sub, "compatible", NULL);
        if ((Compat != NULL) && (AsciiStrCmp (Compat, "mediatek,framebuffer") == 0)) {
          continue;
        }

        if (RangeOverlaps (Start, End, FbBase, FbEnd) ||
            RangeOverlaps (Start, End, UefiWinStart, UefiWinEnd))
        {
          continue;
        }

        Rsv[RsvCount].Start = Start;
        Rsv[RsvCount].End   = End;
        Rsv[RsvCount].NoMap = (FdtGetProp (Fdt, Sub, "no-map", NULL) != NULL);
        NodeName            = FdtGetName (Fdt, Sub, NULL);
        CopyTruncatedName (Rsv[RsvCount].Name, NodeName);
        RsvCount++;
      }
    }
  }

  if (RsvCount == 0) {
    for (Idx = 0; Idx < ARRAY_SIZE (mFallbackReserved); Idx++) {
      Rsv[RsvCount++] = mFallbackReserved[Idx];
    }
  }

  SortAndMergeRanges (Rsv, &RsvCount);

  OutIdx = 0;
  for (Idx = 0; Idx < ARRAY_SIZE (mBaseRegions) && OutIdx < MAX_ARM_MEMORY_REGION_DESCRIPTOR_COUNT - 2; Idx++) {
    mDynamicMemoryMap[OutIdx++] = mBaseRegions[Idx];
  }

  //
  // Add Display Reserved (mapped Normal Non-Cacheable so GOP/SimpleFb/SerialPort
  // writes hit scanout memory immediately with zero D-cache coherency lag).
  //
  ZeroMem (&mDynamicMemoryMap[OutIdx], sizeof (EFI_MEMORY_REGION_DESCRIPTOR));
  AsciiStrCpyS (mDynamicMemoryMap[OutIdx].Name, MAX_MEMORY_REGION_NAME_LENGTH, "Display Reserved");
  mDynamicMemoryMap[OutIdx].Address           = FbBase;
  mDynamicMemoryMap[OutIdx].Length            = FbSize;
  mDynamicMemoryMap[OutIdx].HobOption         = AddMem;
  mDynamicMemoryMap[OutIdx].ResourceType      = MEM_RES;
  mDynamicMemoryMap[OutIdx].ResourceAttribute = SYS_MEM_CAP;
  mDynamicMemoryMap[OutIdx].MemoryType        = Reserv;
  mDynamicMemoryMap[OutIdx].ArmAttributes     = UNCACHED_UNBUFFERED;
  OutIdx++;

  //
  // Add LK dynamic /reserved-memory mblock regions (HobOnlyNoCacheSetting for
  // no-map regions so EMI-MPU protected memory is never speculatively fetched).
  //
  for (Idx = 0; Idx < RsvCount && OutIdx < MAX_ARM_MEMORY_REGION_DESCRIPTOR_COUNT - 1; Idx++) {
    ZeroMem (&mDynamicMemoryMap[OutIdx], sizeof (EFI_MEMORY_REGION_DESCRIPTOR));
    CopyMem (mDynamicMemoryMap[OutIdx].Name, Rsv[Idx].Name, MAX_MEMORY_REGION_NAME_LENGTH);
    mDynamicMemoryMap[OutIdx].Address           = Rsv[Idx].Start;
    mDynamicMemoryMap[OutIdx].Length            = Rsv[Idx].End - Rsv[Idx].Start;
    mDynamicMemoryMap[OutIdx].HobOption         = Rsv[Idx].NoMap ? HobOnlyNoCacheSetting : AddMem;
    mDynamicMemoryMap[OutIdx].ResourceType      = MEM_RES;
    mDynamicMemoryMap[OutIdx].ResourceAttribute = SYS_MEM_CAP;
    mDynamicMemoryMap[OutIdx].MemoryType        = Reserv;
    mDynamicMemoryMap[OutIdx].ArmAttributes     = WRITE_BACK;
    OutIdx++;
  }

  mDynamicMemoryMapCount = OutIdx;
  mMemoryMapInitialized  = TRUE;
}

VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR  **MemoryDescriptor,
  OUT UINT8                         *MemoryDescriptorCount
  )
{
  if (!mMemoryMapInitialized) {
    InitDynamicMemoryMap ();
  }

  *MemoryDescriptor      = mDynamicMemoryMap;
  *MemoryDescriptorCount = mDynamicMemoryMapCount;
}
