##
#  Coolpad CPDAY11 (MediaTek MT6789 / Helio G99) EDK2 / Project Mu DSC
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

################################################################################
#
# Defines Section
#
################################################################################
[Defines]
  PLATFORM_NAME                  = cpday11
  PLATFORM_GUID                  = 9C4D1E72-5A8B-4F31-9B14-6E2D8C7A4B11
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/cpday11Pkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = cpday11Pkg/cpday11.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0

!include MT6789Pkg/MT6789Pkg.dsc.inc

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000

  #
  # UEFI Stack (clean DRAM window right after 4 MiB UEFI FD @ 0x52000000)
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0x52400000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # MT6789 Arch Timer Frequency Fallback (13 MHz)
  #
  gSiliciumPkgTokenSpaceGuid.PcdTimerFreqOverwrite|13000000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Coolpad"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"CPDAY11"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"cpday11"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"Coolpad_CPDAY11"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"CPDAY11 (MT6789)"

  #
  # Simple Frame Buffer (IL79505A: 720x1158 visible, 736 px / 2944 B scanline stride, ARGB8888)
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|720
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferStride|736
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|1158
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32

  #
  # UEFI Shell
  #
  gEfiShellPkgTokenSpaceGuid.PcdShellProfileMask|0x1F

[LibraryClasses]
  #
  # SEC & Memory Libraries
  #
  PlatformSecLib|cpday11Pkg/Library/PlatformSecLib/PlatformSecLib.inf
  MemoryMapLib|cpday11Pkg/Library/MemoryMapLib/MemoryMapLib.inf
  RamManagerLib|cpday11Pkg/Library/RamManagerLib/RamManagerLib.inf

  #
  # Input, RTC & Boot Options Libraries
  #
  KeypadDeviceLib|cpday11Pkg/Library/KeypadDeviceLib/KeypadDeviceLib.inf
  RealTimeClockLib|cpday11Pkg/Library/MT6358RtcLib/MT6358RtcLib.inf
  PlatformBootOptionsLib|cpday11Pkg/Library/PlatformBootOptionsLib/PlatformBootOptionsLib.inf

  #
  # SCSI & Shell Libraries
  #
  UefiScsiLib|MdePkg/Library/UefiScsiLib/UefiScsiLib.inf
  ShellLib|ShellPkg/Library/UefiShellLib/UefiShellLib.inf
  ShellCommandLib|ShellPkg/Library/UefiShellCommandLib/UefiShellCommandLib.inf
  ShellCEntryLib|ShellPkg/Library/UefiShellCEntryLib/UefiShellCEntryLib.inf
  HandleParsingLib|ShellPkg/Library/UefiHandleParsingLib/UefiHandleParsingLib.inf
  OrderedCollectionLib|MdePkg/Library/BaseOrderedCollectionRedBlackTreeLib/BaseOrderedCollectionRedBlackTreeLib.inf
  BcfgCommandLib|ShellPkg/Library/UefiShellBcfgCommandLib/UefiShellBcfgCommandLib.inf
  AcpiViewCommandLib|ShellPkg/Library/UefiShellAcpiViewCommandLib/UefiShellAcpiViewCommandLib.inf

[Components]
  #
  # Storage: MT6789 UFS + EDK2 UFS/SCSI Stack + Nested GPT (`super`)
  #
  MediaTekPkg/Drivers/MtkUfsHciDxe/MtkUfsHciDxe.inf
  MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiDiskDxe/ScsiDiskDxe.inf
  cpday11Pkg/Drivers/NestedGptDiskDxe/NestedGptDiskDxe.inf

  #
  # LK Live FDT Preservation + EFI_DT_FIXUP_PROTOCOL
  #
  cpday11Pkg/Drivers/LkFdtDxe/LkFdtDxe.inf

  #
  # Input
  #
  SiliciumPkg/Drivers/KeypadDxe/KeypadDxe.inf
  SiliciumPkg/Drivers/KeypadDeviceDxe/KeypadDeviceDxe.inf

  #
  # Platform Applications
  #
  cpday11Pkg/Applications/RebootFastbootApp/RebootFastbootApp.inf

  #
  # UEFI Shell
  #
  ShellPkg/Application/Shell/Shell.inf {
    <PcdsFixedAtBuild>
      gEfiShellPkgTokenSpaceGuid.PcdShellLibAutoInitialize|FALSE
      gEfiMdePkgTokenSpaceGuid.PcdUefiLibMaxPrintBufferSize|16000
    <LibraryClasses>
      NULL|ShellPkg/Library/UefiShellLevel2CommandsLib/UefiShellLevel2CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel1CommandsLib/UefiShellLevel1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel3CommandsLib/UefiShellLevel3CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDriver1CommandsLib/UefiShellDriver1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellInstall1CommandsLib/UefiShellInstall1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDebug1CommandsLib/UefiShellDebug1CommandsLib.inf
  }
