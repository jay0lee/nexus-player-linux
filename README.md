# Mainline Linux & Ubuntu 26.04 LTS on the ASUS/Google Nexus Player (`fugu`)

Turn a 2014 **ASUS/Google Nexus Player (`fugu`)** — powered by a 64-bit quad-core **Intel Atom Z3560 ("Moorefield")** SoC — into a quiet, fanless, **mainline Linux (`6.18.67` LTS `x86_64`) + Ubuntu 26.04 LTS (`amd64`)** headless Linux server booting standalone from internal eMMC.

Instead of porting an ancient Android 3.10 BSP kernel, this project chainloads **upstream U-Boot** as a **runtime SFI → ACPI 6.6 bridge** directly from the stock unlocked bootloader (`droidboot`), allowing modern mainline x86_64 Linux kernels and standard Ubuntu `amd64` userspace packages to run natively.

---

## Highlights

- **Formal ACPI 6.6 Compliance:** U-Boot translates Moorefield's legacy SFI tables into standard ACPI tables (`RSDP`, `XSDT`, `FACP`, `FACS`, `DSDT`, `APIC`, `MCFG`, `CSRT`, `SPCR`) passing **`135 / 135` `fwts` checks (`0` failures, `0` warnings)** and **`iasl` (`0` errors, `0` warnings)**.
- **Standalone Cold-Boot & Hands-Free Reboot:** Boots directly from internal `8 GiB` eMMC into Ubuntu 26.04 LTS on power-on, supports unattended `sudo reboot` (via ACPI/PCI `0xCF9`), and includes a persistent-DRAM U-Boot watchdog fallback guard (`FUGUTRY1`) so early-boot kernel failures automatically recover.
- **Full `500 MHz – 1.833 GHz` P-State Scaling & Die Thermals:** Custom `intel_pstate` Moorefield support (`schedutil` governor) scales all 4 cores from `500 MHz` (`37°C` idle) up to `1.833 GHz` (`53–56°C` under full 4-core `stress-ng` load, well below `90°C` `TjMax`), monitored via `coretemp`.
- **Micro-USB Composite Gadget (SSH + Serial Console):** Single Micro-USB cable provides both `CDC NCM` Ethernet (`~39.6 MB/s` sustained `scp`) and a `CDC ACM` serial console (`/dev/ttyGS0`) for out-of-band administration without needing a monitor or keyboard.
- **Native `x86_64` Server Features:** Hardware **`AES-NI`** (`275 MB/s` single-core `AES-128-GCM`), hardware **Intel VT-x (`/dev/kvm`)**, **WireGuard**, **`nftables`/`iptables`**, **FUSE/OverlayFS**, **5 GHz 802.11ac Wi-Fi**, **Bluetooth 4.1**, **ZRAM swap**, and standard Debian `.deb` kernel/module packaging (`linux-image-6.18.67-fugu`).

---

## Hardware Support Matrix

| Subsystem | Hardware | Status | Notes |
| :--- | :--- | :---: | :--- |
| **CPU & SMP** | Intel Atom Z3560 (4C/4T Silvermont `x86_64`) | **Working** | `500 MHz – 1.833 GHz` via `intel_pstate` (`schedutil`) |
| **Thermal Sensors** | Per-core Digital Thermal Sensors (`dtherm`) | **Working** | `coretemp` (`hwmon0`), `TjMax = 90°C` |
| **Virtualization** | Intel VT-x (`vmx` + EPT) | **Working** | `kvm_intel.ko` → `/dev/kvm` |
| **Hardware Crypto** | Intel AES-NI + PCLMULQDQ + SSSE3 | **Working** | `275 MB/s` single-core `AES-128-GCM` |
| **Internal Storage** | `8 GiB` eMMC (`mmcblk0`, HS DDR52) | **Working** | `82.2 MB/s` buffered read; `~5.8 GiB` ext4 rootfs on `mmcblk0p11` |
| **RAM & Swap** | `1 GiB` LPDDR3 (`942 MiB` usable) | **Working** | `~87 MiB` used at idle + `512 MiB` `/dev/zram0` swap |
| **Wi-Fi** | Broadcom `BCM4354` (SDIO, 2×2 802.11ac) | **Working** | `brcmfmac` + `wpa_supplicant` (requires firmware extracted from stock Android) |
| **Bluetooth 4.1** | Broadcom `BCM4354` (HSUART0 + DMA) | **Working** | `hci_bcm` + `8250_mid` + `bnep.ko` (BlueZ) |
| **Micro-USB Port** | Synopsys `DWC3` + Shady Cove PMIC UTMI | **Working** | Composite `CDC NCM` Ethernet (`usb0`) + `CDC ACM` serial (`ttyGS0`) |
| **HDMI Console** | 1080p Linear Framebuffer (`0x3f700000`) | **Working** | `1920x1080x32` `simpledrm` console (`tty1`) |
| **GPIO & Pinctrl** | Moorefield FLIS + Tangier GPIO (`192` pins) | **Working** | `pinctrl-moorefield`, `gpio-merrifield` |
| **Bottom Button** | GPIO 62 (`key_connect`) | **Working** | ACPI `PRP0001` `gpio-keys` (`/dev/input/event0`) |
| **RTC & Watchdog** | CMOS RTC (`rtc0`) & Intel SCU Watchdog | **Working** | `rtc_cmos` + `intel-mid_wdt` (disarms 90s boot WDT on probe) |
| **I2C / HDMI-CEC MCU** | DesignWare I2C1 → ITE `IT8566` (`0x66`/`0x68`) | **Detected** | Exposed via `/dev/i2c-1`; no mainline CEC/front-LED driver |
| **3D GPU / Video** | Imagination PowerVR `G6430` (Series 6) | **Not Supported** | No upstream DRM/KMS driver; headless/framebuffer console only |
| **HDMI Audio** | Intel SST Audio DSP (`00:0d.0`) | **Not Supported** | No upstream Moorefield SST topology/firmware |

---

## Getting Started: Prebuilt Binaries vs. Build from Source

Choose whichever path fits you best — full instructions for both are in **[docs/installation-guide.md](docs/installation-guide.md)**:

- **Option A — Quick Install (Prebuilt Open-Source Binaries):** Download the 100% open-source, blob-free binaries (`u-boot-fugu.bin`, `vmlinuz-6.18.67-fugu`, `linux-image-6.18.67-fugu_6.18.67-1_amd64.deb`, `initrd-ubuntu-fugu-oss.cpio.gz`, `fugu-uboot-standalone-oss.img`, `fugu-uboot-ram-rescue-oss.img`) directly from **[GitHub Releases](https://github.com/jay0lee/nexus-player-linux/releases/latest)** — no cross-compiler required. Micro-USB SSH/serial, eMMC, 1080p HDMI, `500–1833 MHz` P-states, `coretemp`, `/dev/kvm`, and AES-NI work out of the box; to enable Wi-Fi/Bluetooth, extract your device's Broadcom `BCM4354` blobs from stock Android and append them with `scripts/append_brcm_firmware.sh`.
- **Option B — Compile Everything from Source:** Apply our clean patches to upstream U-Boot `v2027.01-rc4` and vanilla Linux `6.18.67` LTS using the scripts in `scripts/`.

---

## Documentation

Detailed technical write-ups covering everything that made this work:

- **[Installation Guide (`docs/installation-guide.md`)](docs/installation-guide.md)** — Complete step-by-step walkthrough: unlocking, backing up all 15 eMMC partitions, extracting Broadcom firmware, cross-compiling U-Boot & Linux `6.18.67`, installing Ubuntu 26.04 LTS to eMMC, and restoring stock Android if ever needed.
- **[Boot Architecture & Watchdog Guard (`docs/architecture.md`)](docs/architecture.md)** — How `droidboot` → U-Boot → Linux → Ubuntu chains together, eMMC partition safety rules, and the persistent-DRAM `FUGUTRY1` self-healing fallback mechanism.
- **[U-Boot SFI → ACPI 6.6 Bridge (`docs/acpi-shim.md`)](docs/acpi-shim.md)** — Design of our `DSDT`, `FADT 6.6`, `MADT rev 7`, `MCFG`, `CSRT`, and `SPCR` tables, and how we achieved `135/135` `fwts` compliance.
- **[Linux 6.18.67 Moorefield Kernel Patches (`docs/kernel-patches.md`)](docs/kernel-patches.md)** — Deep dive into every kernel patch (DWC3 UTMI + Shady Cove PMIC `DP/DM` switch, `intel_pstate` 500–1833 MHz VID interpolation, CPA-safe `.ko` module loading, SCU watchdog disarm, and boot warning fixes).
- **[Benchmarks & Validation (`docs/benchmarks.md`)](docs/benchmarks.md)** — Live `fwts`/`iasl` audit tables, 4-core `1.833 GHz` `stress-ng` thermal curves, crypto/eMMC/USB measurements, microcode status, and Raspberry Pi performance comparison.

---

## Repository Layout

```text
├── docs/                                         # Detailed architecture, ACPI, kernel, install & benchmark docs
├── u-boot/
│   ├── patches/0001-fugu-sfi-acpi-bridge.patch   # Patch against upstream U-Boot v2027.01-rc4
│   ├── arch/x86/dts/fugu.dts                     # Nexus Player U-Boot device tree
│   ├── board/intel/fugu/                         # Board init, DSDT ASL, U-Boot env, Kconfig/Makefile
│   └── configs/fugu_defconfig                    # U-Boot defconfig for Nexus Player
├── kernel/
│   ├── patches/0001-fugu-moorefield-linux-6.18.67.patch  # Patch against vanilla Linux 6.18.67 LTS
│   └── fugu-6.18.67.config                       # Verified kernel .config (built-in boot + loadable .ko modules)
└── scripts/
    ├── prepare_emmc_in_twrp.sh                   # End-to-end TWRP eMMC prep & U-Boot flasher
    ├── append_brcm_firmware.sh                   # Appends user-extracted BCM4354 blobs to blob-free initrd
    ├── mkbootimg_fugu.py                         # AOSP boot.img packer (packs U-Boot as second stage)
    ├── decode_sfi.py                             # Intel SFI table decoder
    ├── build_kernel.sh                           # Kernel configuration & cross-build helper
    ├── build_ubuntu_initrd.sh                    # Minimal Ubuntu initramfs builder (e2fsck + optional firmware)
    ├── build_installer_images.sh                 # Automated eMMC installer image builder
    ├── ondevice_install_ubuntu.sh                # On-device Ubuntu 26.04 LTS rootfs installer
    ├── package_kernel_deb.sh                     # Debian linux-image-*.deb packager
    └── recover_and_validate.sh                   # RAM-rescue boot, install & validation helper
```

> [!NOTE]
> **Proprietary Firmware Blobs Not Included:** Broadcom `BCM4354` Wi-Fi/Bluetooth firmware (`brcmfmac4354-sdio.{bin,txt,clm_blob}`, `BCM.hcd`) is proprietary and must be extracted from your own Nexus Player's stock Android `system`/`factory` partitions during the backup step (covered in [docs/installation-guide.md](docs/installation-guide.md)).

---

## Credits & AI Collaboration Disclaimer

This project was engineered, debugged, and validated end-to-end on real ASUS/Google Nexus Player (`fugu`) hardware by the repository owner working collaboratively with **Gemini 4 Carbon** and **Gemini 4 Neon** — from dumping and decoding live Intel SFI tables, authoring the `135/135` `fwts`-passing U-Boot SFI → ACPI `6.6` bridge, and reverse-engineering the Shady Cove PMIC / DWC3 USB gadget registers, to implementing `500 MHz – 1.833 GHz` Moorefield `intel_pstate` scaling and CPA-safe loadable `.ko` modules on mainline Linux `6.18.67` LTS. Every patch, ACPI table, boot image, and benchmark in this repository was compiled and verified live on physical hardware.

