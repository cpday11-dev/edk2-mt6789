/**
  Coolpad CPDAY11 (MT6789) Hardware Keypad Device Library.

  Hardware button mapping (verified against mt6789-coolpad-cpday11.dts):
    - Volume Up   (SCAN_UP)        : MT6789 SoC Keypad @ 0x10010000, KP_MEM1 (+0x04) bit 0 active-low
    - Volume Down (SCAN_DOWN)      : MT6358/MT6366 PMIC homekey (TOPSTATUS bit 3 active-low)
    - Power       (ENTER / combos) : MT6358/MT6366 PMIC pwrkey  (TOPSTATUS bit 1 active-low)
    - Action Key  (SCAN_ESC)       : MT6789 GPIO 43 active-low

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Library/BaseMemoryLib.h>
#include <Library/BitmapLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/KeypadDeviceLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/MtkGpio.h>
#include <Protocol/MtkPmic.h>

#define MT6789_KPD_DEFAULT_BASE  0x10010000ULL
#define MT6789_KPD_MEM1_OFFSET   0x04U
#define CPDAY11_ACTION_GPIO      43U

#define MS2NS(ms)  (((UINT64)(ms)) * 1000000ULL)

typedef enum {
  KEY_TYPE_UNKNOWN,
  KEY_TYPE_KEYPAD_MMIO,
  KEY_TYPE_PMIC_HOME,
  KEY_TYPE_PMIC_PWR,
  KEY_TYPE_GPIO_ACTIVE_LOW,
} KEY_TYPE;

typedef struct {
  KEY_CONTEXT  EfiKeyContext;
  KEY_TYPE     Type;
  UINT32       Pin;
} KEY_CONTEXT_PRIVATE;

STATIC MTK_GPIO_PROTOCOL             *mGpioProtocol   = NULL;
STATIC MTK_PMIC_PROTOCOL             *mPmicProtocol   = NULL;
STATIC EFI_PHYSICAL_ADDRESS          mKeypadBase      = MT6789_KPD_DEFAULT_BASE;

STATIC UINTN  gBitmapScanCodes[BITMAP_NUM_WORDS (0x18)]    = { 0 };
STATIC UINTN  gBitmapUnicodeChars[BITMAP_NUM_WORDS (0x7F)] = { 0 };

STATIC EFI_KEY_DATA  gKeyDataPowerDown      = { .Key = { .ScanCode = SCAN_RIGHT } };
STATIC EFI_KEY_DATA  gKeyDataPowerUp        = { .Key = { .ScanCode = SCAN_LEFT } };
STATIC EFI_KEY_DATA  gKeyDataPowerLongpress = { .Key = { .ScanCode = SCAN_ESC } };

STATIC KEY_CONTEXT_PRIVATE  KeyContextVolumeUp;
STATIC KEY_CONTEXT_PRIVATE  KeyContextVolumeDown;
STATIC KEY_CONTEXT_PRIVATE  KeyContextPower;
STATIC KEY_CONTEXT_PRIVATE  KeyContextAction;

STATIC KEY_CONTEXT_PRIVATE  *KeyList[] = {
  &KeyContextVolumeUp,
  &KeyContextVolumeDown,
  &KeyContextPower,
  &KeyContextAction,
};

STATIC
VOID
KeySetState (
  IN UINT16   ScanCode,
  IN CHAR16   UnicodeChar,
  IN BOOLEAN  Value
  )
{
  if ((ScanCode != 0) && (ScanCode < 0x18)) {
    if (Value) {
      BitmapSet (gBitmapScanCodes, ScanCode);
    } else {
      BitmapClear (gBitmapScanCodes, ScanCode);
    }
  }

  if ((UnicodeChar != 0) && (UnicodeChar < 0x7F)) {
    if (Value) {
      BitmapSet (gBitmapUnicodeChars, UnicodeChar);
    } else {
      BitmapClear (gBitmapUnicodeChars, UnicodeChar);
    }
  }
}

STATIC
BOOLEAN
KeyGetState (
  IN UINT16  ScanCode,
  IN CHAR16  UnicodeChar
  )
{
  if ((ScanCode != 0) && (ScanCode < 0x18)) {
    if (!BitmapTest (gBitmapScanCodes, ScanCode)) {
      return FALSE;
    }
  }

  if ((UnicodeChar != 0) && (UnicodeChar < 0x7F)) {
    if (!BitmapTest (gBitmapUnicodeChars, UnicodeChar)) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
VOID
LibKeyInitializeKeyContext (
  IN OUT KEY_CONTEXT  *Context
  )
{
  SetMem (&Context->KeyData, sizeof (Context->KeyData), 0);
  Context->Time      = 0;
  Context->State     = KEYSTATE_RELEASED;
  Context->Repeat    = FALSE;
  Context->Longpress = FALSE;
}

STATIC
VOID
LibKeyUpdateKeyStatus (
  IN OUT KEY_CONTEXT        *Context,
  IN     KEYPAD_RETURN_API  *KeypadReturnApi,
  IN     BOOLEAN            IsPressed,
  IN     UINT64             Delta
  )
{
  KeySetState (Context->KeyData.Key.ScanCode, Context->KeyData.Key.UnicodeChar, IsPressed);
  Context->Time += Delta;

  switch (Context->State) {
    case KEYSTATE_RELEASED:
      if (IsPressed) {
        Context->Time  = 0;
        Context->State = KEYSTATE_PRESSED;
      }

      break;

    case KEYSTATE_PRESSED:
      if (IsPressed) {
        if (Context->Repeat && (Context->Time >= MS2NS (100))) {
          KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
          Context->Time   = 0;
          Context->Repeat = TRUE;
        } else if (!Context->Longpress && (Context->Time >= MS2NS (500))) {
          if (Context->KeyData.Key.UnicodeChar == CHAR_CARRIAGE_RETURN) {
            if (KeyGetState (SCAN_DOWN, 0)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerDown);
            } else if (KeyGetState (SCAN_UP, 0)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerUp);
            } else {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &gKeyDataPowerLongpress);
            }
          } else {
            if (!KeyGetState (0, CHAR_CARRIAGE_RETURN)) {
              KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
              Context->Time   = 0;
              Context->Repeat = TRUE;
            }
          }

          Context->Longpress = TRUE;
        }
      } else {
        if (!Context->Longpress) {
          KeypadReturnApi->PushEfikeyBufTail (KeypadReturnApi, &Context->KeyData);
          Context->State = KEYSTATE_LONGPRESS_RELEASE;
        } else if (Context->Time >= MS2NS (10)) {
          Context->Time      = 0;
          Context->Repeat    = FALSE;
          Context->Longpress = FALSE;
          Context->State     = KEYSTATE_RELEASED;
        }
      }

      break;

    case KEYSTATE_LONGPRESS_RELEASE:
      Context->Time      = 0;
      Context->Repeat    = FALSE;
      Context->Longpress = FALSE;
      Context->State     = KEYSTATE_RELEASED;
      break;

    default:
      Context->State = KEYSTATE_RELEASED;
      break;
  }
}

EFI_STATUS
EFIAPI
KeypadDeviceConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                    Status;
  EFI_MEMORY_REGION_DESCRIPTOR  KeypadRegion;

  Status = LocateMemoryRegionByName ("Keypad", &KeypadRegion);
  if (!EFI_ERROR (Status) && (KeypadRegion.Address != 0)) {
    mKeypadBase = KeypadRegion.Address;
  }

  Status = gBS->LocateProtocol (&gMediaTekGpioProtocolGuid, NULL, (VOID **)&mGpioProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "cpday11 Keypad: GPIO protocol unavailable (%r)\n", Status));
    mGpioProtocol = NULL;
  }

  Status = gBS->LocateProtocol (&gMediaTekPmicProtocolGuid, NULL, (VOID **)&mPmicProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "cpday11 Keypad: PMIC protocol unavailable (%r)\n", Status));
    mPmicProtocol = NULL;
  }

  // Volume Up: MT6789 SoC keypad matrix (0,0) -> KP_MEM1 bit 0 active-low
  KeyContextVolumeUp.Type = KEY_TYPE_KEYPAD_MMIO;
  KeyContextVolumeUp.Pin  = 0;

  // Volume Down: MT6358/MT6366 PMIC homekey
  KeyContextVolumeDown.Type = KEY_TYPE_PMIC_HOME;
  KeyContextVolumeDown.Pin  = 0;

  // Power: MT6358/MT6366 PMIC pwrkey
  KeyContextPower.Type = KEY_TYPE_PMIC_PWR;
  KeyContextPower.Pin  = 0;

  // Action Key: GPIO43 active-low (only enable if idle HIGH at boot, i.e., pull-up/IES active)
  KeyContextAction.Type = KEY_TYPE_UNKNOWN;
  KeyContextAction.Pin  = CPDAY11_ACTION_GPIO;
  if (mGpioProtocol != NULL) {
    BOOLEAN  IdleLevel = FALSE;
    if (!EFI_ERROR (mGpioProtocol->GetState (CPDAY11_ACTION_GPIO, &IdleLevel)) && IdleLevel) {
      KeyContextAction.Type = KEY_TYPE_GPIO_ACTIVE_LOW;
    } else {
      DEBUG ((DEBUG_WARN, "cpday11 Keypad: GPIO%u idle LOW at boot, disabling Action key\n", CPDAY11_ACTION_GPIO));
    }
  }

  return RETURN_SUCCESS;
}

EFI_STATUS
EFIAPI
KeypadDeviceReset (
  IN KEYPAD_DEVICE_PROTOCOL  *This
  )
{
  LibKeyInitializeKeyContext (&KeyContextVolumeUp.EfiKeyContext);
  KeyContextVolumeUp.EfiKeyContext.KeyData.Key.ScanCode = SCAN_UP;

  LibKeyInitializeKeyContext (&KeyContextVolumeDown.EfiKeyContext);
  KeyContextVolumeDown.EfiKeyContext.KeyData.Key.ScanCode = SCAN_DOWN;

  LibKeyInitializeKeyContext (&KeyContextPower.EfiKeyContext);
  KeyContextPower.EfiKeyContext.KeyData.Key.UnicodeChar = CHAR_CARRIAGE_RETURN;

  LibKeyInitializeKeyContext (&KeyContextAction.EfiKeyContext);
  KeyContextAction.EfiKeyContext.KeyData.Key.ScanCode = SCAN_ESC;

  return EFI_SUCCESS;
}

EFI_STATUS
KeypadDeviceGetKeys (
  IN KEYPAD_DEVICE_PROTOCOL  *This,
  IN KEYPAD_RETURN_API       *KeypadReturnApi,
  IN UINT64                  Delta
  )
{
  UINTN    Index;
  BOOLEAN  IsPressed;

  for (Index = 0; Index < ARRAY_SIZE (KeyList); Index++) {
    KEY_CONTEXT_PRIVATE  *Context = KeyList[Index];
    IsPressed = FALSE;

    switch (Context->Type) {
      case KEY_TYPE_KEYPAD_MMIO:
      {
        UINT16  Mem1 = MmioRead16 ((UINTN)(mKeypadBase + MT6789_KPD_MEM1_OFFSET));
        IsPressed = ((Mem1 & BIT0) == 0);
        break;
      }

      case KEY_TYPE_PMIC_HOME:
        if (mPmicProtocol != NULL) {
          mPmicProtocol->HomeButtonPressed (&IsPressed);
        }

        break;

      case KEY_TYPE_PMIC_PWR:
        if (mPmicProtocol != NULL) {
          mPmicProtocol->PowerButtonPressed (&IsPressed);
        }

        break;

      case KEY_TYPE_GPIO_ACTIVE_LOW:
        if (mGpioProtocol != NULL) {
          BOOLEAN  Level = TRUE;
          if (!EFI_ERROR (mGpioProtocol->GetState (Context->Pin, &Level))) {
            IsPressed = !Level;
          }
        }

        break;

      default:
        continue;
    }

    LibKeyUpdateKeyStatus (&Context->EfiKeyContext, KeypadReturnApi, IsPressed, Delta);
  }

  return EFI_SUCCESS;
}
