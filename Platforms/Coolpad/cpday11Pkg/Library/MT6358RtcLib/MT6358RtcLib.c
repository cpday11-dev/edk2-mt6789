/**
  MediaTek MT6358/MT6366 Real Time Clock Library (1968 hardware epoch).

  Reads the hardware PMIC RTC over MTK_PMIC_WRAPPER_PROTOCOL during Boot
  Services (matching rtc-mt6397.c with MTK_RTC_MIN_YEAR_OFFSET = 68 -> 1968..2095).
  Returns EFI_UNSUPPORTED cleanly after ExitBootServices so the OS owns PMIC Wrapper.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>

#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/RealTimeClockLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>

#include <Protocol/MtkPmicWrapper.h>

#define MT6358_RTC_BASE         0x0588U
#define RTC_BBPU                0x0000U
#define RTC_BBPU_CBUSY          BIT6
#define RTC_TC_SEC              0x000AU
#define RTC_TC_MIN              0x000CU
#define RTC_TC_HOU              0x000EU
#define RTC_TC_DOM              0x0010U
#define RTC_TC_MTH              0x0014U
#define RTC_TC_YEA              0x0016U
#define RTC_WRTGR_MT6358        0x003AU

#define MTK_RTC_MIN_YEAR        1968U

STATIC MTK_PMIC_WRAPPER_PROTOCOL  *mPmicWrapper = NULL;
STATIC EFI_EVENT                  mEbsEvent     = NULL;

STATIC
VOID
EFIAPI
RtcOnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  mPmicWrapper = NULL;
}

STATIC
EFI_STATUS
EnsurePmicWrapper (
  VOID
  )
{
  if (EfiAtRuntime ()) {
    return EFI_UNSUPPORTED;
  }

  if (mPmicWrapper != NULL) {
    return EFI_SUCCESS;
  }

  return gBS->LocateProtocol (&gMediaTekPmicWrapperProtocolGuid, NULL, (VOID **)&mPmicWrapper);
}

STATIC
EFI_STATUS
RtcWriteTrigger (
  VOID
  )
{
  UINT16  Bbpu;
  UINTN   Retry;

  mPmicWrapper->Write ((UINT16)(MT6358_RTC_BASE + RTC_WRTGR_MT6358), 1);

  for (Retry = 0; Retry < 500; Retry++) {
    mPmicWrapper->Read ((UINT16)(MT6358_RTC_BASE + RTC_BBPU), &Bbpu);
    if ((Bbpu & RTC_BBPU_CBUSY) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (200);
  }

  return EFI_TIMEOUT;
}

EFI_STATUS
EFIAPI
LibGetTime (
  OUT EFI_TIME               *Time,
  OUT EFI_TIME_CAPABILITIES  *Capabilities OPTIONAL
  )
{
  EFI_STATUS  Status;
  UINT16      Sec1;
  UINT16      Sec2;
  UINT16      Min;
  UINT16      Hou;
  UINT16      Dom;
  UINT16      Mth;
  UINT16      Yea;
  UINTN       Attempt;

  if (Time == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = EnsurePmicWrapper ();
  if (EFI_ERROR (Status)) {
    return EFI_UNSUPPORTED;
  }

  if (Capabilities != NULL) {
    Capabilities->Resolution = 1;
    Capabilities->Accuracy   = 50000000;
    Capabilities->SetsToZero = FALSE;
  }

  // Double-read seconds to protect against midnight/second rollover
  for (Attempt = 0; Attempt < 3; Attempt++) {
    mPmicWrapper->Read ((UINT16)(MT6358_RTC_BASE + RTC_TC_SEC), &Sec1);
    mPmicWrapper->Read ((UINT16)(MT6358_RTC_BASE + RTC_TC_MIN), &Min);
    mPmicWrapper->Read ((UINT16)(MT6358_RTC_BASE + RTC_TC_HOU), &Hou);
    mPmicWrapper->Read ((UINT16)(MT6358_RTC_BASE + RTC_TC_DOM), &Dom);
    mPmicWrapper->Read ((UINT16)(MT6358_RTC_BASE + RTC_TC_MTH), &Mth);
    mPmicWrapper->Read ((UINT16)(MT6358_RTC_BASE + RTC_TC_YEA), &Yea);
    mPmicWrapper->Read ((UINT16)(MT6358_RTC_BASE + RTC_TC_SEC), &Sec2);
    if ((Sec1 & 0x3FU) == (Sec2 & 0x3FU)) {
      break;
    }
  }

  ZeroMem (Time, sizeof (EFI_TIME));
  Time->Second   = (UINT8)(Sec1 & 0x3FU);
  Time->Minute   = (UINT8)(Min & 0x3FU);
  Time->Hour     = (UINT8)(Hou & 0x1FU);
  Time->Day      = (UINT8)(Dom & 0x1FU);
  Time->Month    = (UINT8)(Mth & 0x0FU);
  Time->Year     = (UINT16)(MTK_RTC_MIN_YEAR + (Yea & 0x7FU));
  Time->TimeZone = EFI_UNSPECIFIED_TIMEZONE;

  if ((Time->Month < 1) || (Time->Month > 12)) {
    Time->Month = 1;
  }

  if ((Time->Day < 1) || (Time->Day > 31)) {
    Time->Day = 1;
  }

  if (Time->Hour > 23) {
    Time->Hour = 0;
  }

  if (Time->Minute > 59) {
    Time->Minute = 0;
  }

  if (Time->Second > 59) {
    Time->Second = 0;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LibSetTime (
  IN EFI_TIME  *Time
  )
{
  EFI_STATUS  Status;

  if (Time == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Time->Year < MTK_RTC_MIN_YEAR) || (Time->Year > MTK_RTC_MIN_YEAR + 127)) {
    return EFI_INVALID_PARAMETER;
  }

  Status = EnsurePmicWrapper ();
  if (EFI_ERROR (Status)) {
    return EFI_UNSUPPORTED;
  }

  mPmicWrapper->Write ((UINT16)(MT6358_RTC_BASE + RTC_TC_SEC), Time->Second & 0x3FU);
  mPmicWrapper->Write ((UINT16)(MT6358_RTC_BASE + RTC_TC_MIN), Time->Minute & 0x3FU);
  mPmicWrapper->Write ((UINT16)(MT6358_RTC_BASE + RTC_TC_HOU), Time->Hour & 0x1FU);
  mPmicWrapper->Write ((UINT16)(MT6358_RTC_BASE + RTC_TC_DOM), Time->Day & 0x1FU);
  mPmicWrapper->Write ((UINT16)(MT6358_RTC_BASE + RTC_TC_MTH), Time->Month & 0x0FU);
  mPmicWrapper->Write ((UINT16)(MT6358_RTC_BASE + RTC_TC_YEA), (UINT16)((Time->Year - MTK_RTC_MIN_YEAR) & 0x7FU));

  return RtcWriteTrigger ();
}

EFI_STATUS
EFIAPI
LibGetWakeupTime (
  OUT BOOLEAN   *Enabled,
  OUT BOOLEAN   *Pending,
  OUT EFI_TIME  *Time
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibSetWakeupTime (
  IN BOOLEAN   Enabled,
  IN EFI_TIME  *Time OPTIONAL
  )
{
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
LibRtcInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  gBS->CreateEvent (
         EVT_SIGNAL_EXIT_BOOT_SERVICES,
         TPL_NOTIFY,
         RtcOnExitBootServices,
         NULL,
         &mEbsEvent
         );
  return EFI_SUCCESS;
}
