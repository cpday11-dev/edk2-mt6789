/**
  Coolpad CPDAY11 (MT6789) RAM Manager Library.

  Reads total DRAM base & size directly from stock MediaTek LK's saved FDT
  (/memory reg) copied by BootShim into CPDAY11_LK_HANDOFF_BASE, avoiding any
  EMI_CONA/EMI_CONH register ambiguity on 12 GiB LPDDR4X SKUs.
  Falls back to 12 GiB @ 0x40000000 if no LK FDT is available.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/RamManagerLib.h>

#include <LkHandoff.h>

EFI_STATUS
GetUsableMemoryRanges (
  OUT EFI_MEMORY_RANGE  **Range,
  OUT UINT8             *RangeCount
  )
{
  CONST CPDAY11_LK_HANDOFF_HEADER  *Hdr;
  CONST VOID                       *Fdt;
  EFI_MEMORY_RANGE                 *LocalRange;
  UINT64                           MemBase;
  UINT64                           MemSize;

  MemBase = FixedPcdGet64 (PcdSystemMemoryBase);
  MemSize = CPDAY11_DEFAULT_MEM_SIZE;

  Hdr = (CONST CPDAY11_LK_HANDOFF_HEADER *)(UINTN)CPDAY11_LK_HANDOFF_BASE;
  if ((Hdr->Magic == CPDAY11_LK_HANDOFF_MAGIC) &&
      (Hdr->FdtSize > 0) &&
      (Hdr->FdtSize <= CPDAY11_LK_HANDOFF_MAX_FDT))
  {
    Fdt = (CONST VOID *)(UINTN)(CPDAY11_LK_HANDOFF_BASE + CPDAY11_LK_HANDOFF_FDT_OFF);
    if (FdtCheckHeader (Fdt) == 0) {
      INT32         MemOff;
      INT32         Len;
      CONST UINT32  *Reg;

      MemOff = FdtSubnodeOffset (Fdt, 0, "memory");
      if (MemOff >= 0) {
        Reg = (CONST UINT32 *)FdtGetProp (Fdt, MemOff, "reg", &Len);
        if ((Reg != NULL) && (Len >= 16)) {
          UINT64  A;
          UINT64  S;

          A = (((UINT64)Fdt32ToCpu (Reg[0])) << 32) | (UINT64)Fdt32ToCpu (Reg[1]);
          S = (((UINT64)Fdt32ToCpu (Reg[2])) << 32) | (UINT64)Fdt32ToCpu (Reg[3]);
          if ((A >= 0x40000000ULL) && (S >= SIZE_512MB)) {
            MemBase = A;
            MemSize = S;
            DEBUG ((DEBUG_INFO, "cpday11 RamManager: LK FDT /memory 0x%llx + 0x%llx (%llu MiB)\n", MemBase, MemSize, MemSize >> 20));
          }
        }
      }
    }
  }

  LocalRange = AllocateZeroPool (sizeof (EFI_MEMORY_RANGE));
  if (LocalRange == NULL) {
    DEBUG ((DEBUG_ERROR, "cpday11 RamManager: AllocateZeroPool failed\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  LocalRange->Address = MemBase;
  LocalRange->Length  = MemSize;

  *Range      = LocalRange;
  *RangeCount = 1;
  return EFI_SUCCESS;
}
