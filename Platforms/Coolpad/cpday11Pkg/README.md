# Coolpad CPDAY11 (`MT6789` / Helio G99) EDK2 / Project Mu Port

> **Status**: Hardware-verified on Coolpad CPDAY11 — boots UEFI logo → `systemd-boot` → Duranium UKI → **Mainline Linux 7.4** (`efi: EFI v2.7 by Project Silicium`, SMBIOS 3.8.0, 12 GiB RAM, UFS, `mediatek-drm` + Mali-G57 GPU, `wlan0`, `wwan0` CCCI modem, USB NCM).

## Architecture Overview

All upstream Project Mu / EDK2 submodules (`Common/Mu`, `Common/Mu_OEM_Sample`, `Mu_Basecore`, `Silicium-ACPI`, `openssl`) are referenced directly from upstream without forks.

| Component | Path | Responsibility |
| --- | --- | --- |
| **BootShim** | `BootShim/BootShim.S`, `BootShim/Makefile`, `build_uefi.py` | ARM64 Linux header (`text_offset=0`, `image_size=0x401000`, `flags=0x0A`, `ARM\x64`); preserves stock LK `x0` live FDT + `CurrentEL` into `0x52440000` (`CP11FDT\0` + blob at `+0x1000`); overlap-safe relocation of 4 MiB FD to `0x52000000`; native MediaTek LZ4 legacy compression (`lz4 -l -9`) and Header v4 without ramdisk |
| **Display Stride & Alpha** | `Silicon/Silicium/SiliciumPkg/{Drivers/SimpleFbDxe,Library/FrameBufferSerialPortLib}` | Adds `PcdFrameBufferStride` (`736` px) decoupled from `PcdFrameBufferWidth` (`720` px) to prevent 16-px row shearing on IL79505A / MT6789 DISP OVL, and forces `Alpha=0xFF` on 32-bit BGRA `Blt` fills/transfers so UEFI GOP text & logos render at 100% opacity over LK's ARGB8888 OVL layer |
| **Boot Logo** | `Platforms/Coolpad/cpday11Pkg/Resources/{BootLogo,NoBootOS,MassStorage}.bmp` | Project Renegade boot logo (`260×360` 24-bpp BMP, `≤ 40%` of `720×1158` display per `BootGraphicsLib` spec) plus `256×256` fallback icons |
| **MT6789 UFS** | `Silicon/MediaTek/MediaTekPkg/Drivers/MtkUfsHciDxe/` | `EDKII_UFS_HOST_CONTROLLER_PROTOCOL` (`0x11270000`, WC common buffers + `< 4 GiB` cache-aligned bounce DMA) + `EDKII_UFS_HC_PLATFORM_PROTOCOL` (v3, 26 MHz RefClk, ATF SMC `0xC2000276`, UniPro LPM/LCC/CG DME, HS-G3 2-lane Rate-B power mode switch, `ExitBootServices` quiesce) |
| **SEC & MemoryMap** | `Platforms/Coolpad/cpday11Pkg/Library/{PlatformSecLib,MemoryMapLib,RamManagerLib}/` | Disables TOPRGU WDT (`0x10007000=0x22000000`); wakes primary GICv3 Redistributor (`GICR_WAKER.ProcessorSleep=0`) for ARM Timer PPI interrupts; invalidates D-cache on LK handoff; dynamically parses LK FDT `videolfb` (`UNCACHED_UNBUFFERED`) & `/reserved-memory` (`HobOnlyNoCacheSetting` for `no-map` EMI-MPU regions) + `/memory` (12 GiB); fixes upstream `MemoryAllocationHelper.c` `EFI_MEMORY_WB`/`EFI_MEMORY_UC` attribute bug |
| **LK FDT & Fixup** | `Platforms/Coolpad/cpday11Pkg/Drivers/LkFdtDxe/` | Preserves live LK FDT; installs both EBBR 4-arg `EFI_DT_FIXUP_PROTOCOL` (`{e617d64c-...}`, used by `systemd-stub`/GRUB) and MdePkg 3-arg `gDtFixupProtocolGuid` (full parity with `cpday11-dev/u-boot-mtk-g99`); installs patched mainline DTB as `gFdtTableGuid` |
| **Nested GPT (`super`)** | `Platforms/Coolpad/cpday11Pkg/Drivers/NestedGptDiskDxe/` | Binds `gEfiDiskIoProtocolGuid` (`BY_DRIVER`, priority `0x08` below `FatDxe`/`PartitionDxe`); exposes nested GPT inside Android `super` so `PartitionDxe` + `FatDxe` + `BdsDxe` auto-discover `\EFI\BOOT\BOOTAA64.EFI` |
| **Input, RTC, Boot Menu** | `Platforms/Coolpad/cpday11Pkg/{Library/KeypadDeviceLib,Library/MT6358RtcLib,Library/PlatformBootOptionsLib,Applications/RebootFastbootApp}/` & `MediaTekPkg/Drivers/GpioDxe/` | Fixes inverted `GpioGetDir()` polarity (`0=INPUT`); VolUp (`KP_MEM1` bit 0), VolDown (`MT6358` homekey), Power (`MT6358` pwrkey), Action Key (`GPIO43` → Esc with idle-LOW guard); MT6358/MT6366 PMIC RTC (1968 epoch); UEFI Shell & Reboot-to-Fastboot (`WDT_NONRST_REG2 |= 0x03` + PSCI cold reset) |

## Host Prerequisites

Install the build toolchain and utilities on x86_64 Linux:

- `git`, `python3`, `python3-venv`
- `clang`, `lld`, `llvm`, `nasm`, `make`, `gcc-aarch64-linux-gnu` (`aarch64-linux-gnu-gcc`)
- `mono` (`mono-devel`) & `nuget` (used by Project Mu `stuart_update` external dependencies)
- `lz4`, `cpio`, `gzip` (and optionally `mkbootimg`; falls back to in-tree `Resources/Scripts/mkbootimg.py`)

## Build Instructions

```bash
# 1. Clone this repository (branch: cpday11)
git clone --branch cpday11 https://github.com/cpday11-dev/edk2-mt6789.git
cd edk2-mt6789

# 2. Create an isolated Python virtual environment for Project Mu stuart tools
python3 -m venv .venv
.venv/bin/pip install -r pip-requirements.txt

# 3. Build RELEASE and/or DEBUG (stuart_setup auto-fetches required upstream submodules on first build)
./build_cpday11.sh RELEASE
# Or build both RELEASE and DEBUG:
./build_cpday11.sh
```

### Environment Variables

`build_cpday11.sh` supports the following optional overrides:

- `OUT_DIR` — Output directory for exported images and `SHA256SUMS` (default: `./out`).
- `VENV_DIR` / `PYTHON` — Path to the Python venv or interpreter (auto-detects `./.venv` or `../.venv`).
- `KERNEL_DTB` — Path to an updated mainline `mt6789-coolpad-cpday11.dtb` to embed into the UEFI FV (restores the in-tree blob on exit so the git worktree remains clean).
- `DTB_IMG` — Path to a pre-built `0xd7b7ab1e` dtimg-wrapped DTB for `vendor_boot_edk2.img` (auto-generated from `KERNEL_DTB` or the in-tree DTB if omitted).
- `MKBOOTIMG` — Path to `mkbootimg` (defaults to system `mkbootimg` or `Resources/Scripts/mkbootimg.py`).

### Exported Artifacts

- `boot_edk2_release.img` / `boot_edk2_debug.img` — Android Boot Header v4 (`os_version=16.0.0`, `os_patch_level=2026-08`, LZ4 legacy, `ramdisk_size=0`) flashed to `boot_a`/`boot_b`.
- `vendor_boot_edk2.img` — Skeleton Android Vendor Boot Header v4 carrying the `0xd7b7ab1e`-wrapped CPDAY11 DTB for stock MediaTek LK runtime FDT population.
- `SILICIUM_UEFI_{release,debug}.fd` (+ `-bootshim` / `-bootshim.lz4`) — Raw 4 MiB UEFI firmware volumes.

## On-Device Flashing Notes

> **Safety rules**: Always verify `current-slot`, `slot-successful`, and `slot-retry-count` before flashing; **NEVER** run `fastboot set_active` and **NEVER** wipe `userdata` or `metadata` unless intentionally reinstalling.

```bash
# Check active slot health first
fastboot getvar current-slot
fastboot getvar slot-successful:a
fastboot getvar slot-retry-count:a

# Flash RELEASE (clean boot logo) or DEBUG (on-screen serial log) to the active boot slot
fastboot flash boot_a out/boot_edk2_release.img
fastboot flash vendor_boot_a out/vendor_boot_edk2.img
fastboot reboot
```

For full Nura Duranium (Mainline Linux 7.4) installation and reproducible build automation, see [cpday11-dev/docs](https://github.com/cpday11-dev/docs) and [cpday11-dev/nura-duranium-build](https://github.com/cpday11-dev/nura-duranium-build).
