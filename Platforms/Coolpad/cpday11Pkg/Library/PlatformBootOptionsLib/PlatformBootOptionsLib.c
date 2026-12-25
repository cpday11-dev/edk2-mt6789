/**
  Coolpad CPDAY11 Platform Boot Options Library.

  Registers UEFI Shell and Reboot to Fastboot in the Boot Manager menu.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Library/MemoryAllocationLib.h>
#include <Library/PlatformBootOptionsLib.h>

#include <Guid/FileInfo.h>

extern EFI_GUID  gUefiShellFileGuid;
extern EFI_GUID  gCpday11RebootFastbootAppGuid;

VOID
GetPlatformBootOptions (
  OUT EFI_PLATFORM_BOOT_OPTION  **BootOption,
  OUT UINT8                     *BootOptionCount
  )
{
  EFI_PLATFORM_BOOT_OPTION  *Options;

  Options = AllocateZeroPool (sizeof (EFI_PLATFORM_BOOT_OPTION) * 2);
  if (Options == NULL) {
    *BootOption      = NULL;
    *BootOptionCount = 0;
    return;
  }

  Options[0].AppName       = L"UEFI Shell";
  Options[0].AppGuid       = &gUefiShellFileGuid;
  Options[0].LoadAttribute = LOAD_OPTION_ACTIVE;

  Options[1].AppName       = L"Reboot to Fastboot";
  Options[1].AppGuid       = &gCpday11RebootFastbootAppGuid;
  Options[1].LoadAttribute = LOAD_OPTION_ACTIVE;

  *BootOption      = Options;
  *BootOptionCount = 2;
}
