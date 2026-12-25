/**
  Coolpad CPDAY11 Reboot to Fastboot UEFI Application.

  Writes MediaTek LK fastboot magic (0x03) to TOPRGU WDT_NONRST_REG2
  (0x10007024 bits [3:0], preserving upper bits [31:4]) and triggers
  a cold PSCI reset.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Library/IoLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include <LkHandoff.h>

EFI_STATUS
EFIAPI
RebootFastbootMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINTN   RegAddr;
  UINT32  Val;

  Print (L"Rebooting Coolpad CPDAY11 into LK Fastboot...\n");

  RegAddr = (UINTN)(CPDAY11_WDT_BASE + CPDAY11_WDT_NONRST_REG2_OFF);
  Val     = MmioRead32 (RegAddr);
  Val     = (Val & ~0x0FU) | CPDAY11_REBOOT_MODE_FASTBOOT;
  MmioWrite32 (RegAddr, Val);

  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  return EFI_SUCCESS;
}
