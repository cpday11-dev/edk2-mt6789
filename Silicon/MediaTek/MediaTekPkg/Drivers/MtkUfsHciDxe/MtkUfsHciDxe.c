/**
  MediaTek MT6789 (Helio G99) UFS Host Controller & Platform Protocol Driver.

  Produces:
    1. EDKII_UFS_HOST_CONTROLLER_PROTOCOL backed by MT6789 UFSHCI MMIO (0x11270000)
       with explicit ARM64 non-coherent DMA cache maintenance and bounce buffering.
    2. EDKII_UFS_HC_PLATFORM_PROTOCOL implementing MT6789-specific HCE, ATF SMC
       RefClk / Device Reset, UniPro LPM / LCC / SavePower / Clock-Gating hooks
       (verified against hardware on Coolpad CPDAY11 in U-Boot ufs-mediatek.c).
    3. ExitBootServices teardown disabling UTMRLRSR, UTRLRSR, IE, and HCE for
       clean handover to Linux ufs-mediatek.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <IndustryStandard/UfsHci.h>

#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/UfsHostController.h>
#include <Protocol/UfsHostControllerPlatform.h>

//
// MT6789 UFSHCI default MMIO base & vendor registers
//
#define MTK_UFS_DEFAULT_BASE             0x11270000ULL
#define MTK_UFS_MMIO_SIZE                0x3000ULL

#define REG_UFS_AHIT                     0x18U
#define REG_UFS_IS                       0x20U
#define REG_UFS_IE                       0x24U
#define REG_UFS_HCS                      0x30U
#define REG_UFS_HCE                      0x34U
#define REG_UFS_UTRLRSR                  0x60U
#define REG_UFS_UTMRLRSR                 0x80U
#define REG_UFS_XOUFS_CTRL               0x140U
#define REG_UFS_REFCLK_CTRL              0x144U
#define REG_UFS_MTK_IP_VER               0x2240U

#define UFS_IS_UPMS                      BIT4
#define UFS_HCS_UPMCRS_SHIFT             8U
#define UFS_HCS_UPMCRS_MASK              0x7U
#define UFS_PWR_LOCAL                    0x1U

#define REFCLK_RELEASE                   0x0U
#define REFCLK_REQUEST                   BIT0
#define REFCLK_ACK                       BIT1
#define REFCLK_REQ_TIMEOUT_US            3000U

//
// MediaTek ATF SiP SMC for UFS (ARM_SMCCC_FAST_CALL | SMC_64 | SIP | 0x276)
//
#define MTK_SIP_UFS_CONTROL              0xC2000276ULL
#define UFS_MTK_SIP_DEVICE_RESET         BIT1
#define UFS_MTK_SIP_REF_CLK_NOTIFICATION BIT3

//
// UniPro / MediaTek DME MIB attributes
//
#define UIC_CMD_DME_GET                  0x01U
#define UIC_CMD_DME_SET                  0x02U
#define UIC_CMD_DME_PEER_GET             0x03U
#define PA_LOCAL_TX_LCC_ENABLE           0x155EU
#define PA_ACTIVETXDATALANES             0x1560U
#define PA_CONNECTEDTXDATALANES          0x1561U
#define PA_TXGEAR                        0x1568U
#define PA_TXTERMINATION                 0x1569U
#define PA_HSSERIES                      0x156AU
#define PA_PWRMODE                       0x1571U
#define PA_ACTIVERXDATALANES             0x1580U
#define PA_CONNECTEDRXDATALANES          0x1581U
#define PA_RXGEAR                        0x1583U
#define PA_RXTERMINATION                 0x1584U
#define PA_MAXRXHSGEAR                   0x1587U
#define PA_HS_MODE_B                     2U
#define UFS_FAST_MODE                    1U
#define UFS_MAX_HS_GEAR                  3U
#define VS_DEBUGCLOCKENABLE              0xD0A1U
#define VS_SAVEPOWERCONTROL              0xD0A6U
#define VS_UNIPROPOWERDOWNCONTROL        0xD0A8U
#define VS_DEEP_STALL_REG                0x1585U

#define TX_SYMBOL_CLK_REQ_FORCE          BIT5
#define RX_SYMBOL_CLK_GATE_EN            BIT0
#define SYS_CLK_GATE_EN                  BIT2
#define TX_CLK_GATE_EN                   BIT3

#define CACHE_LINE_SIZE                  64U

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  EFI_DEVICE_PATH_PROTOCOL  End;
} MTK_UFS_DEVICE_PATH;
#pragma pack()

typedef struct {
  EDKII_UFS_HOST_CONTROLLER_OPERATION  Operation;
  VOID                                 *HostAddress;
  VOID                                 *BounceBuffer;
  UINTN                                NumberOfBytes;
  UINTN                                BouncePages;
} MTK_UFS_DMA_MAP;

STATIC EFI_PHYSICAL_ADDRESS  mUfsHcBase         = MTK_UFS_DEFAULT_BASE;
STATIC EFI_EVENT             mExitBootEvent     = NULL;
STATIC EFI_HANDLE            mUfsControllerHdl  = NULL;

// {8E47C2D0-5A13-4B9E-9F12-6C8A3D5E1127}
STATIC MTK_UFS_DEVICE_PATH  mMtkUfsDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
        (UINT8)(sizeof (VENDOR_DEVICE_PATH)),
        (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8)
      }
    },
    { 0x8E47C2D0, 0x5A13, 0x4B9E, { 0x9F, 0x12, 0x6C, 0x8A, 0x3D, 0x5E, 0x11, 0x27 } }
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    {
      (UINT8)(END_DEVICE_PATH_LENGTH),
      (UINT8)((END_DEVICE_PATH_LENGTH) >> 8)
    }
  }
};

STATIC
VOID
MtkUfsSmc (
  IN UINTN  Cmd,
  IN UINTN  Arg1,
  IN UINTN  Arg2
  )
{
  ARM_SMC_ARGS  SmcArgs;

  ZeroMem (&SmcArgs, sizeof (SmcArgs));
  SmcArgs.Arg0 = MTK_SIP_UFS_CONTROL;
  SmcArgs.Arg1 = Cmd;
  SmcArgs.Arg2 = Arg1;
  SmcArgs.Arg3 = Arg2;
  ArmCallSmc (&SmcArgs);
}

STATIC
EFI_STATUS
MtkUfsDmeGet (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *DriverIntf,
  IN  UINT16                         Attr,
  OUT UINT32                         *Value
  )
{
  EFI_STATUS         Status;
  EDKII_UIC_COMMAND  UicCmd;

  ZeroMem (&UicCmd, sizeof (UicCmd));
  UicCmd.Opcode = UIC_CMD_DME_GET;
  UicCmd.Arg1   = ((UINT32)Attr << 16);
  Status        = DriverIntf->UfsExecUicCommand (DriverIntf, &UicCmd);
  if (!EFI_ERROR (Status) && (Value != NULL)) {
    *Value = UicCmd.Arg3;
  }

  return Status;
}

STATIC
EFI_STATUS
MtkUfsDmePeerGet (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *DriverIntf,
  IN  UINT16                         Attr,
  OUT UINT32                         *Value
  )
{
  EFI_STATUS         Status;
  EDKII_UIC_COMMAND  UicCmd;

  ZeroMem (&UicCmd, sizeof (UicCmd));
  UicCmd.Opcode = UIC_CMD_DME_PEER_GET;
  UicCmd.Arg1   = ((UINT32)Attr << 16);
  Status        = DriverIntf->UfsExecUicCommand (DriverIntf, &UicCmd);
  if (!EFI_ERROR (Status) && (Value != NULL)) {
    *Value = UicCmd.Arg3;
  }

  return Status;
}

STATIC
EFI_STATUS
MtkUfsDmeSet (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *DriverIntf,
  IN UINT16                         Attr,
  IN UINT32                         Value
  )
{
  EDKII_UIC_COMMAND  UicCmd;

  ZeroMem (&UicCmd, sizeof (UicCmd));
  UicCmd.Opcode = UIC_CMD_DME_SET;
  UicCmd.Arg1   = ((UINT32)Attr << 16);
  UicCmd.Arg3   = Value;
  return DriverIntf->UfsExecUicCommand (DriverIntf, &UicCmd);
}

STATIC
VOID
MtkUfsSwitchToHighSpeedMode (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *DriverIntf
  )
{
  UINT32  LaneRx;
  UINT32  LaneTx;
  UINT32  GearRx;
  UINT32  GearTx;
  UINT32  Status;
  UINT32  Elapsed;

  LaneRx = 0;
  LaneTx = 0;
  GearRx = 0;
  GearTx = 0;

  if (EFI_ERROR (MtkUfsDmeGet (DriverIntf, PA_CONNECTEDRXDATALANES, &LaneRx)) ||
      EFI_ERROR (MtkUfsDmeGet (DriverIntf, PA_CONNECTEDTXDATALANES, &LaneTx)) ||
      (LaneRx == 0) || (LaneTx == 0))
  {
    return;
  }

  if (EFI_ERROR (MtkUfsDmeGet (DriverIntf, PA_MAXRXHSGEAR, &GearRx)) ||
      EFI_ERROR (MtkUfsDmePeerGet (DriverIntf, PA_MAXRXHSGEAR, &GearTx)) ||
      (GearRx == 0) || (GearTx == 0))
  {
    return;
  }

  if (GearRx > UFS_MAX_HS_GEAR) {
    GearRx = UFS_MAX_HS_GEAR;
  }

  if (GearTx > UFS_MAX_HS_GEAR) {
    GearTx = UFS_MAX_HS_GEAR;
  }

  if (EFI_ERROR (MtkUfsDmeSet (DriverIntf, PA_RXGEAR, GearRx)) ||
      EFI_ERROR (MtkUfsDmeSet (DriverIntf, PA_ACTIVERXDATALANES, LaneRx)) ||
      EFI_ERROR (MtkUfsDmeSet (DriverIntf, PA_RXTERMINATION, 1)) ||
      EFI_ERROR (MtkUfsDmeSet (DriverIntf, PA_TXGEAR, GearTx)) ||
      EFI_ERROR (MtkUfsDmeSet (DriverIntf, PA_ACTIVETXDATALANES, LaneTx)) ||
      EFI_ERROR (MtkUfsDmeSet (DriverIntf, PA_TXTERMINATION, 1)) ||
      EFI_ERROR (MtkUfsDmeSet (DriverIntf, PA_HSSERIES, PA_HS_MODE_B)))
  {
    DEBUG ((DEBUG_WARN, "MtkUfsHciDxe: HS gear MIB setup failed, staying in PWM-G1\n"));
    return;
  }

  MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_IS), UFS_IS_UPMS);
  if (EFI_ERROR (MtkUfsDmeSet (DriverIntf, PA_PWRMODE, (UFS_FAST_MODE << 4) | UFS_FAST_MODE))) {
    DEBUG ((DEBUG_WARN, "MtkUfsHciDxe: PA_PWRMODE HS change failed\n"));
    return;
  }

  Elapsed = 0;
  do {
    Status = (MmioRead32 ((UINTN)(mUfsHcBase + REG_UFS_HCS)) >> UFS_HCS_UPMCRS_SHIFT) & UFS_HCS_UPMCRS_MASK;
    if (Status == UFS_PWR_LOCAL) {
      MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_IS), UFS_IS_UPMS);
      DEBUG ((DEBUG_INFO, "MtkUfsHciDxe: switched to HS-G%u/%u %ux%u lanes Rate-B\n", GearRx, GearTx, LaneRx, LaneTx));
      return;
    }

    MicroSecondDelay (100);
    Elapsed += 100;
  } while (Elapsed < 500000U);

  DEBUG ((DEBUG_WARN, "MtkUfsHciDxe: HS power mode wait timeout (upmcrs=0x%x)\n", Status));
}

STATIC
EFI_STATUS
MtkUfsSetupRefClk (
  IN BOOLEAN  On
  )
{
  UINT32  Val;
  UINT32  Elapsed;

  // PRE_CHANGE = 0
  MtkUfsSmc (UFS_MTK_SIP_REF_CLK_NOTIFICATION, On ? 1 : 0, 0);

  if (On) {
    MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_REFCLK_CTRL), REFCLK_REQUEST);
  } else {
    MicroSecondDelay (10);
    MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_REFCLK_CTRL), REFCLK_RELEASE);
  }

  Elapsed = 0;
  do {
    Val = MmioRead32 ((UINTN)(mUfsHcBase + REG_UFS_REFCLK_CTRL));
    if (((Val & REFCLK_ACK) >> 1) == (Val & REFCLK_REQUEST)) {
      if (On) {
        MicroSecondDelay (10);
      }

      // POST_CHANGE = 1
      MtkUfsSmc (UFS_MTK_SIP_REF_CLK_NOTIFICATION, On ? 1 : 0, 1);
      return EFI_SUCCESS;
    }

    MicroSecondDelay (200);
    Elapsed += 200;
  } while (Elapsed < REFCLK_REQ_TIMEOUT_US);

  DEBUG ((DEBUG_WARN, "MtkUfsHciDxe: refclk ack timeout (reg=0x%x)\n", Val));
  if (On) {
    MtkUfsSmc (UFS_MTK_SIP_REF_CLK_NOTIFICATION, 0, 1);
  }

  return EFI_TIMEOUT;
}

STATIC
VOID
MtkUfsDeviceReset (
  VOID
  )
{
  MtkUfsSmc (UFS_MTK_SIP_DEVICE_RESET, 0, 0);
  MicroSecondDelay (15);
  MtkUfsSmc (UFS_MTK_SIP_DEVICE_RESET, 1, 0);
  MicroSecondDelay (15000);
}

//
// EDKII_UFS_HOST_CONTROLLER_PROTOCOL implementation
//

STATIC
EFI_STATUS
EFIAPI
MtkUfsGetMmioBar (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  OUT UINTN                               *MmioBar
  )
{
  if ((This == NULL) || (MmioBar == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *MmioBar = (UINTN)mUfsHcBase;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsAllocateBuffer (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN  EFI_ALLOCATE_TYPE                   Type,
  IN  EFI_MEMORY_TYPE                     MemoryType,
  IN  UINTN                               Pages,
  OUT VOID                                **HostAddress,
  IN  UINT64                              Attributes
  )
{
  EFI_STATUS            Status;
  EFI_PHYSICAL_ADDRESS  Addr;

  if ((This == NULL) || (HostAddress == NULL) || (Pages == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((MemoryType != EfiBootServicesData) && (MemoryType != EfiRuntimeServicesData)) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // Allocate below 4 GiB for maximum UFSHCI compatibility.
  //
  Addr   = 0xFFFFFFFFULL;
  Status = gBS->AllocatePages (AllocateMaxAddress, MemoryType, Pages, &Addr);
  if (EFI_ERROR (Status)) {
    Status = gBS->AllocatePages (AllocateAnyPages, MemoryType, Pages, &Addr);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  ZeroMem ((VOID *)(UINTN)Addr, EFI_PAGES_TO_SIZE (Pages));
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Addr, EFI_PAGES_TO_SIZE (Pages));

  //
  // Map common buffers as Normal Non-Cacheable (EFI_MEMORY_WC -> MT_NORMAL_NC)
  // so UTRL/UTMRL/Command Descriptors are coherent between CPU and UFSHCI DMA
  // while permitting arbitrary alignment access.
  //
  Status = gDS->SetMemorySpaceAttributes (Addr, EFI_PAGES_TO_SIZE (Pages), EFI_MEMORY_WC);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "MtkUfsHciDxe: SetMemorySpaceAttributes(WC) @ 0x%llx failed: %r\n", Addr, Status));
  }

  *HostAddress = (VOID *)(UINTN)Addr;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsFreeBuffer (
  IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN UINTN                               Pages,
  IN VOID                                *HostAddress
  )
{
  EFI_PHYSICAL_ADDRESS  Addr;

  if ((This == NULL) || (HostAddress == NULL) || (Pages == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Addr = (EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress;
  gDS->SetMemorySpaceAttributes (Addr, EFI_PAGES_TO_SIZE (Pages), EFI_MEMORY_WB);
  return gBS->FreePages (Addr, Pages);
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsMap (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL   *This,
  IN     EDKII_UFS_HOST_CONTROLLER_OPERATION  Operation,
  IN     VOID                                 *HostAddress,
  IN OUT UINTN                                *NumberOfBytes,
  OUT    EFI_PHYSICAL_ADDRESS                 *DeviceAddress,
  OUT    VOID                                 **Mapping
  )
{
  MTK_UFS_DMA_MAP       *MapInfo;
  EFI_PHYSICAL_ADDRESS  BounceAddr;
  UINTN                 Pages;
  BOOLEAN               NeedBounce;

  if ((This == NULL) || (HostAddress == NULL) || (NumberOfBytes == NULL) ||
      (DeviceAddress == NULL) || (Mapping == NULL))
  {
    return EFI_INVALID_PARAMETER;
  }

  MapInfo = AllocateZeroPool (sizeof (MTK_UFS_DMA_MAP));
  if (MapInfo == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  MapInfo->Operation     = Operation;
  MapInfo->HostAddress   = HostAddress;
  MapInfo->NumberOfBytes = *NumberOfBytes;

  if (Operation == EdkiiUfsHcOperationBusMasterCommonBuffer) {
    WriteBackInvalidateDataCacheRange (HostAddress, *NumberOfBytes);
    *DeviceAddress = (EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress;
    *Mapping       = MapInfo;
    return EFI_SUCCESS;
  }

  BOOLEAN  Above4G;

  Above4G = (((UINT64)(UINTN)HostAddress + (UINT64)(*NumberOfBytes)) > 0x100000000ULL);

  NeedBounce = Above4G ||
               ((Operation == EdkiiUfsHcOperationBusMasterWrite) &&
                ((((UINTN)HostAddress & (CACHE_LINE_SIZE - 1)) != 0) ||
                 ((*NumberOfBytes & (CACHE_LINE_SIZE - 1)) != 0)));

  if (NeedBounce && (*NumberOfBytes > 0)) {
    Pages      = EFI_SIZE_TO_PAGES (*NumberOfBytes);
    BounceAddr = 0xFFFFFFFFULL;
    if (EFI_ERROR (gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, Pages, &BounceAddr))) {
      if (EFI_ERROR (gBS->AllocatePages (AllocateAnyPages, EfiBootServicesData, Pages, &BounceAddr))) {
        FreePool (MapInfo);
        return EFI_OUT_OF_RESOURCES;
      }
    }

    MapInfo->BounceBuffer = (VOID *)(UINTN)BounceAddr;
    MapInfo->BouncePages  = Pages;
    if (Operation == EdkiiUfsHcOperationBusMasterRead) {
      CopyMem (MapInfo->BounceBuffer, HostAddress, *NumberOfBytes);
      WriteBackDataCacheRange (MapInfo->BounceBuffer, EFI_PAGES_TO_SIZE (Pages));
    } else {
      WriteBackInvalidateDataCacheRange (MapInfo->BounceBuffer, EFI_PAGES_TO_SIZE (Pages));
    }

    *DeviceAddress = BounceAddr;
  } else {
    if (*NumberOfBytes > 0) {
      if (Operation == EdkiiUfsHcOperationBusMasterRead) {
        WriteBackDataCacheRange (HostAddress, *NumberOfBytes);
      } else {
        WriteBackInvalidateDataCacheRange (HostAddress, *NumberOfBytes);
      }
    }

    *DeviceAddress = (EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress;
  }

  MemoryFence ();
  *Mapping = MapInfo;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsUnmap (
  IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN VOID                                *Mapping
  )
{
  MTK_UFS_DMA_MAP  *MapInfo;

  if ((This == NULL) || (Mapping == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  MapInfo = (MTK_UFS_DMA_MAP *)Mapping;
  MemoryFence ();

  if (MapInfo->Operation == EdkiiUfsHcOperationBusMasterWrite) {
    if (MapInfo->BounceBuffer != NULL) {
      InvalidateDataCacheRange (MapInfo->BounceBuffer, EFI_PAGES_TO_SIZE (MapInfo->BouncePages));
      CopyMem (MapInfo->HostAddress, MapInfo->BounceBuffer, MapInfo->NumberOfBytes);
      gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)MapInfo->BounceBuffer, MapInfo->BouncePages);
    } else if (MapInfo->NumberOfBytes > 0) {
      InvalidateDataCacheRange (MapInfo->HostAddress, MapInfo->NumberOfBytes);
    }
  } else if (MapInfo->Operation == EdkiiUfsHcOperationBusMasterRead) {
    if (MapInfo->BounceBuffer != NULL) {
      gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)MapInfo->BounceBuffer, MapInfo->BouncePages);
    }
  } else if (MapInfo->Operation == EdkiiUfsHcOperationBusMasterCommonBuffer) {
    if (MapInfo->NumberOfBytes > 0) {
      InvalidateDataCacheRange (MapInfo->HostAddress, MapInfo->NumberOfBytes);
    }
  }

  FreePool (MapInfo);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsFlush (
  IN EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This
  )
{
  MemoryFence ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsMmioRead (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL        *This,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer
  )
{
  UINTN  Index;
  UINTN  Addr;

  if ((This == NULL) || (Buffer == NULL) || (Offset >= MTK_UFS_MMIO_SIZE)) {
    return EFI_INVALID_PARAMETER;
  }

  Addr = (UINTN)(mUfsHcBase + Offset);
  switch (Width) {
    case EfiUfsHcWidthUint8:
      for (Index = 0; Index < Count; Index++) {
        ((UINT8 *)Buffer)[Index] = MmioRead8 (Addr + Index);
      }

      break;

    case EfiUfsHcWidthUint16:
      for (Index = 0; Index < Count; Index++) {
        ((UINT16 *)Buffer)[Index] = MmioRead16 (Addr + Index * 2);
      }

      break;

    case EfiUfsHcWidthUint32:
      for (Index = 0; Index < Count; Index++) {
        ((UINT32 *)Buffer)[Index] = MmioRead32 (Addr + Index * 4);
      }

      break;

    case EfiUfsHcWidthUint64:
      for (Index = 0; Index < Count; Index++) {
        ((UINT64 *)Buffer)[Index] = MmioRead64 (Addr + Index * 8);
      }

      break;

    default:
      return EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsMmioWrite (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL        *This,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer
  )
{
  UINTN  Index;
  UINTN  Addr;

  if ((This == NULL) || (Buffer == NULL) || (Offset >= MTK_UFS_MMIO_SIZE)) {
    return EFI_INVALID_PARAMETER;
  }

  Addr = (UINTN)(mUfsHcBase + Offset);
  switch (Width) {
    case EfiUfsHcWidthUint8:
      for (Index = 0; Index < Count; Index++) {
        MmioWrite8 (Addr + Index, ((UINT8 *)Buffer)[Index]);
      }

      break;

    case EfiUfsHcWidthUint16:
      for (Index = 0; Index < Count; Index++) {
        MmioWrite16 (Addr + Index * 2, ((UINT16 *)Buffer)[Index]);
      }

      break;

    case EfiUfsHcWidthUint32:
      for (Index = 0; Index < Count; Index++) {
        MmioWrite32 (Addr + Index * 4, ((UINT32 *)Buffer)[Index]);
      }

      break;

    case EfiUfsHcWidthUint64:
      for (Index = 0; Index < Count; Index++) {
        MmioWrite64 (Addr + Index * 8, ((UINT64 *)Buffer)[Index]);
      }

      break;

    default:
      return EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}

STATIC EDKII_UFS_HOST_CONTROLLER_PROTOCOL  mMtkUfsHcProtocol = {
  MtkUfsGetMmioBar,
  MtkUfsAllocateBuffer,
  MtkUfsFreeBuffer,
  MtkUfsMap,
  MtkUfsUnmap,
  MtkUfsFlush,
  MtkUfsMmioRead,
  MtkUfsMmioWrite
};

//
// EDKII_UFS_HC_PLATFORM_PROTOCOL implementation (MT6789)
//

STATIC
EFI_STATUS
EFIAPI
MtkUfsOverrideHcInfo (
  IN     EFI_HANDLE         ControllerHandle,
  IN OUT EDKII_UFS_HC_INFO  *HcInfo
  )
{
  if (HcInfo == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  // Disable Auto-Hibernate8 capability bit (BIT23) matching ufs-mediatek
  HcInfo->Capabilities &= ~BIT23;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsPlatformCallback (
  IN     EFI_HANDLE                            ControllerHandle,
  IN     EDKII_UFS_HC_PLATFORM_CALLBACK_PHASE  CallbackPhase,
  IN OUT VOID                                  *CallbackData
  )
{
  EDKII_UFS_HC_DRIVER_INTERFACE  *DriverIntf;
  EFI_STATUS                     Status;
  UINT32                         Val;

  DriverIntf = (EDKII_UFS_HC_DRIVER_INTERFACE *)CallbackData;

  switch (CallbackPhase) {
    case EdkiiUfsHcPreHce:
      // Disable AH8 idle timer
      MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_AHIT), 0);

      // Enable CLK_CG early to bypass abnormal ERR_CHK signal
      Val = MmioRead32 ((UINTN)(mUfsHcBase + REG_UFS_XOUFS_CTRL));
      MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_XOUFS_CTRL), Val | 0x80U);

      // Enable UFS reference clock and pulse hardware RST_n via ATF SMC
      MtkUfsSetupRefClk (TRUE);
      MtkUfsDeviceReset ();
      DEBUG ((DEBUG_INFO, "MtkUfsHciDxe: PreHce done (IP_VER=0x%08x)\n", MmioRead32 ((UINTN)(mUfsHcBase + REG_UFS_MTK_IP_VER))));
      return EFI_SUCCESS;

    case EdkiiUfsHcPostHce:
      return EFI_SUCCESS;

    case EdkiiUfsHcPreLinkStartup:
      if (DriverIntf == NULL) {
        return EFI_INVALID_PARAMETER;
      }

      // Exit UniPro LPM
      MtkUfsDmeSet (DriverIntf, VS_UNIPROPOWERDOWNCONTROL, 0);

      // Disable TX LCC before link startup
      Status = MtkUfsDmeSet (DriverIntf, PA_LOCAL_TX_LCC_ENABLE, 0);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "MtkUfsHciDxe: PA_LOCAL_TX_LCC_ENABLE set failed: %r\n", Status));
      }

      // Disable UniPro deep stall (BIT6)
      Val = 0;
      if (!EFI_ERROR (MtkUfsDmeGet (DriverIntf, VS_SAVEPOWERCONTROL, &Val))) {
        Val &= ~BIT6;
        MtkUfsDmeSet (DriverIntf, VS_SAVEPOWERCONTROL, Val);
        MtkUfsDmeSet (DriverIntf, VS_DEEP_STALL_REG, Val);
      }

      return EFI_SUCCESS;

    case EdkiiUfsHcPostLinkStartup:
      if (DriverIntf == NULL) {
        return EFI_INVALID_PARAMETER;
      }

      // Enable UniPro clock gating
      Val = 0;
      if (!EFI_ERROR (MtkUfsDmeGet (DriverIntf, VS_SAVEPOWERCONTROL, &Val))) {
        Val |= (RX_SYMBOL_CLK_GATE_EN | SYS_CLK_GATE_EN | TX_CLK_GATE_EN);
        MtkUfsDmeSet (DriverIntf, VS_SAVEPOWERCONTROL, Val);
      }

      Val = 0;
      if (!EFI_ERROR (MtkUfsDmeGet (DriverIntf, VS_DEBUGCLOCKENABLE, &Val))) {
        Val &= ~TX_SYMBOL_CLK_REQ_FORCE;
        MtkUfsDmeSet (DriverIntf, VS_DEBUGCLOCKENABLE, Val);
      }

      // Negotiate High-Speed Gear (HS-G3 2-lane Rate-B) so large UKI loads take < 1s
      MtkUfsSwitchToHighSpeedMode (DriverIntf);

      DEBUG ((DEBUG_INFO, "MtkUfsHciDxe: PostLinkStartup done\n"));
      return EFI_SUCCESS;

    default:
      return EFI_SUCCESS;
  }
}

STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL  mMtkUfsHcPlatformProtocol = {
  EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION,
  MtkUfsOverrideHcInfo,
  MtkUfsPlatformCallback,
  EdkiiUfsCardRefClkFreq26Mhz,
  FALSE,
  FALSE
};

STATIC
VOID
EFIAPI
MtkUfsOnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  DEBUG ((DEBUG_INFO, "MtkUfsHciDxe: ExitBootServices quiesce\n"));
  // Cleanly quiesce UFSHCI so Linux ufs-mediatek can re-probe cleanly
  MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_UTMRLRSR), 0);
  MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_UTRLRSR), 0);
  MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_IE), 0);
  MmioWrite32 ((UINTN)(mUfsHcBase + REG_UFS_HCE), 0);
  MemoryFence ();
}

EFI_STATUS
EFIAPI
MtkUfsHciDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                    Status;
  EFI_MEMORY_REGION_DESCRIPTOR  UfsRegion;

  Status = LocateMemoryRegionByName ("UFS HCI", &UfsRegion);
  if (!EFI_ERROR (Status) && (UfsRegion.Address != 0)) {
    mUfsHcBase = UfsRegion.Address;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mUfsControllerHdl,
                  &gEfiDevicePathProtocolGuid,
                  &mMtkUfsDevicePath,
                  &gEdkiiUfsHostControllerProtocolGuid,
                  &mMtkUfsHcProtocol,
                  &gEdkiiUfsHcPlatformProtocolGuid,
                  &mMtkUfsHcPlatformProtocol,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "MtkUfsHciDxe: InstallMultipleProtocolInterfaces failed: %r\n", Status));
    return Status;
  }

  gBS->CreateEvent (
         EVT_SIGNAL_EXIT_BOOT_SERVICES,
         TPL_NOTIFY,
         MtkUfsOnExitBootServices,
         NULL,
         &mExitBootEvent
         );

  DEBUG ((DEBUG_INFO, "MtkUfsHciDxe: MT6789 UFSHCI registered @ 0x%llx\n", mUfsHcBase));
  return EFI_SUCCESS;
}
