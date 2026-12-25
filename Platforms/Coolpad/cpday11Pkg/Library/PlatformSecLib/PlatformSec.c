/**
  Coolpad CPDAY11 (MT6789) SEC Platform Initialization.

  Disables MediaTek TOPRGU watchdog and invalidates D-cache over the
  BootShim LK FDT handoff region before ArmConfigureMmu enables D-cache.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/PlatformSecLib.h>

#include <LkHandoff.h>

#define WDT_MODE_KEY               0x22000000U
#define MT6789_GICR_BASE           0x0C040000ULL
#define GICR_WAKER_OFFSET          0x14U
#define GICR_WAKER_PROCESSOR_SLEEP BIT1
#define GICR_WAKER_CHILDREN_ASLEEP BIT2

STATIC
VOID
ClearBootFrameBuffer (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_MEMORY_REGION_DESCRIPTOR  FbRegion;

  Status = LocateMemoryRegionByName ("Display Reserved", &FbRegion);
  if (!EFI_ERROR (Status) && (FbRegion.Address != 0) && (FbRegion.Length != 0)) {
    ZeroMem ((VOID *)(UINTN)FbRegion.Address, (UINTN)FbRegion.Length);
  }
}

STATIC
VOID
WakeGicRedistributor (
  VOID
  )
{
  UINTN   GicrWaker;
  UINT32  Val;
  UINT32  Spin;

  GicrWaker = (UINTN)(MT6789_GICR_BASE + GICR_WAKER_OFFSET);
  Val       = MmioRead32 (GicrWaker);
  if ((Val & GICR_WAKER_PROCESSOR_SLEEP) != 0) {
    MmioWrite32 (GicrWaker, Val & ~GICR_WAKER_PROCESSOR_SLEEP);
    for (Spin = 0; Spin < 1000000U; Spin++) {
      if ((MmioRead32 (GicrWaker) & GICR_WAKER_CHILDREN_ASLEEP) == 0) {
        break;
      }
    }
  }
}

STATIC
VOID
DisableWatchDogTimer (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_MEMORY_REGION_DESCRIPTOR  WDogRegion;

  Status = LocateMemoryRegionByName ("WatchDog Timer", &WDogRegion);
  if (EFI_ERROR (Status)) {
    MmioWrite32 (CPDAY11_WDT_BASE, WDT_MODE_KEY);
    return;
  }

  MmioWrite32 (WDogRegion.Address, WDT_MODE_KEY);
}

VOID
PlatformInitialize (
  VOID
  )
{
  //
  // Ensure D-cache has no stale lines covering the LK FDT handoff buffer
  // written by BootShim with D-cache off before MMU/D-cache is enabled.
  //
  InvalidateDataCacheRange (
    (VOID *)(UINTN)CPDAY11_LK_HANDOFF_BASE,
    (UINTN)CPDAY11_LK_HANDOFF_SIZE
    );

  //
  // Disable MediaTek TOPRGU watchdog so UEFI menu/shell never triggers WDT reset.
  //
  DisableWatchDogTimer ();

  //
  // Clear stock LK's "Orange State" banner from the framebuffer immediately in
  // both RELEASE and DEBUG builds so only our UEFI logo & UI appear.
  //
  ClearBootFrameBuffer ();

  //
  // Ensure primary CPU GICv3 Redistributor is awake (ProcessorSleep=0) so
  // ARM Arch Timer PPI (IRQ 30) and UEFI WaitForEvent timers fire cleanly.
  //
  WakeGicRedistributor ();
}
