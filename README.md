# Project Silicium UEFI — Coolpad CPDAY11 (`MT6789`) Fork

This fork of [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) adds full LK-chainloaded EDK2 / Project Mu UEFI firmware support for **Coolpad CPDAY11 (MediaTek MT6789 / Helio G99)** on the `cpday11` branch (default bootloader for [Nura Duranium / Mainline Linux 7.4](https://github.com/cpday11-dev/docs)).

- **Device Port Documentation & Build Guide**: [Platforms/Coolpad/cpday11Pkg/README.md](Platforms/Coolpad/cpday11Pkg/README.md)
- **One-Command Build & Image Packager**: [`./build_cpday11.sh`](build_cpday11.sh) (`RELEASE` / `DEBUG` → Android Boot Header v4 `boot_edk2_*.img` + `vendor_boot_edk2.img`)
- **Upstream Submodules**: Unmodified — all Project Mu / EDK2 submodules (`Common/Mu`, `Common/Mu_OEM_Sample`, `Mu_Basecore`, `Silicium-ACPI`, `openssl`) point directly to their upstream repositories.

---

## Upstream Project Silicium README

<!-- ![Banner](https://github.com/Project-Silicium/Mu-Silicium/blob/main/Resources/Pictures/Banner.png) -->

## Description

This Project focuses on Making ARM-Based Devices Boot Operating Systems like Windows or Linux using Custom UEFI Firmware.

## Resources

- [Status](Status.md)
- [Building](Building.md)
- [Guides](https://github.com/Project-Silicium/Guides/blob/main/README.md)
- [Discord Server](https://discord.gg/Dx2QgMx7Sv)

## Frequently asked Questions

### **Is my Device Supported in this Project?**
- To Check if your Device is Supported, Take a Look at the Status Page Referenced in the Section Above.

### **What do I do if my Device isn't Supported in this Project?**
- We made some Guides that Explain How to Port your Device that are Referenced in the Section Above.

## Credits

[Microsoft](https://github.com/microsoft/) for their [Project Mu](https://microsoft.github.io/mu/) which Powers this Project. <br>
[WOA-Project](https://github.com/WOA-Project/) for their [mu_andromeda_platforms](https://github.com/WOA-Project/mu_andromeda_platforms/) which is used as Base for this Project. <br>
[Project Aloha](https://github.com/Project-Aloha/) for their [mu_aloha_platforms](https://github.com/Project-Aloha/mu_aloha_platforms/) which is used as Reference for some SoCs. <br>
[Open Surface RT](https://openrt.gitbook.io/open-surfacert/) for their Help on Tegra Related Stuff.

[sonic011gamer](https://github.com/sonic011gamer/) and [halal-beef](https://github.com/halal-beef/) for their Amazing Work on Exynos Related Stuff.

## License

All code except drivers in `GPLDrivers` & `GPLApplications` & `GPLLibrary` directories are licensed under BSD-2-Clause. <br />
GPL Drivers are licensed under `GPLv2` or later license.
