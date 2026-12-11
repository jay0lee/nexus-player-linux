# Mainline Linux & Ubuntu 26.04 LTS on the ASUS/Google Nexus Player (`fugu`)

Turn a 2014 **ASUS/Google Nexus Player (`fugu`)** into a quiet, fanless **Ubuntu 26.04 LTS (`amd64`, Linux `7.0`)** PC or home server — booting standalone from internal storage with **1080p@60Hz HDMI graphics (Wayland & X11)**, **HDMI audio**, Wi-Fi, Bluetooth, single-cable Micro-USB administration, and **automatic weekly `apt` kernel updates**.

Instead of being stuck on Android 8.0 and a 2014 Linux 3.10 kernel, this project runs a standard `ubuntu-minimal` Ubuntu 26.04 LTS system on Ubuntu's official `linux-source-7.0.0` kernel (with AppArmor 4, `initramfs-tools`, `netplan`, `systemd-zram-generator`, and `systemd-timesyncd`) updated via standard `.deb` packages from a GPG-signed APT repository.

![Nexus Player running Ubuntu 26.04 LTS (GNOME 50 Wayland) at 1080p@60Hz with Google Chrome, fastfetch in Ptyxis, and GNOME System Monitor](docs/images/fugu-ubuntu-desktop.png)

---

## What Works

- **Ubuntu 26.04 LTS (`amd64`) + Official Ubuntu `7.0` Kernel & APT Repo:** Runs Ubuntu's official `linux-source-7.0.0` kernel (with AppArmor 4) and stays automatically updated via `sudo apt update && sudo apt upgrade` from our GPG-signed APT repository (built & SLSA-attested weekly by GitHub Actions).
- **1080p@60Hz HDMI Desktop & Audio (Wayland & X11):** Open-source PowerVR `G6430` GPU firmware and Linux display/audio driver providing tear-free `60 Hz` HDMI output, **multi-channel 32–192 kHz ALSA HDMI audio**, a hardware mouse cursor, hardware-accelerated 2D graphics, and support for lightweight desktops including **Labwc (Wayland)**, **Lubuntu / LXQt (X11)**, and **Xubuntu / XFCE (X11)**.
- **Standalone Boot & Hands-Free Reboot:** Boots straight from the internal `8 GiB` eMMC on power-on, supports unattended `sudo reboot`, and automatically falls back to recovery if a bad kernel update fails to boot.
- **Full CPU Performance & Thermals:** Scales all 4 cores smoothly from `500 MHz` (`~37°C` idle) up to `1.833 GHz` (`~55°C` under full load) with live die temperature monitoring.
- **Single-Cable Micro-USB Access:** Plugging a Micro-USB cable into another computer exposes both a fast USB Ethernet interface (`~40 MB/s`) for SSH and a USB serial console — handy when running without a keyboard or monitor.
- **Full `x86_64` Capabilities:** Hardware AES-NI encryption (`275 MB/s`), Intel VT-x virtualization (`/dev/kvm`), 5 GHz 802.11ac Wi-Fi, Bluetooth 4.1, WireGuard, Docker/FUSE/OverlayFS, and ZRAM swap.

---

## Hardware Support Matrix

| Subsystem | Hardware | Status | Notes |
| :--- | :--- | :---: | :--- |
| **CPU** | Intel Atom Z3560 (4-core `x86_64`) | **Working** | `500 MHz – 1.833 GHz` dynamic scaling |
| **Thermal Sensors** | On-die CPU thermal sensors | **Working** | Monitored via `sensors` / `hwmon` |
| **Virtualization & Crypto** | Intel VT-x & AES-NI | **Working** | `/dev/kvm` and hardware AES acceleration |
| **Internal Storage** | `8 GiB` eMMC | **Working** | `~82 MB/s` read; `~5.8 GiB` usable ext4 rootfs |
| **RAM & Swap** | `1 GiB` LPDDR3 | **Working** | `~90 MiB` idle RAM + `512 MiB` ZRAM swap |
| **HDMI Display & GUI** | 1080p@60Hz HDMI + PowerVR `G6430` | **Working** | Wayland (`Labwc`) & X11 (`LXQt`, `XFCE`) with 2D acceleration & HW cursor (no 3D OpenGL/Vulkan yet) |
| **Wi-Fi** | Broadcom `BCM4354` (5 GHz 802.11ac) | **Working** | Requires firmware extracted from your device's stock Android |
| **Bluetooth 4.1** | Broadcom `BCM4354` | **Working** | Standard BlueZ stack (uses extracted Broadcom firmware) |
| **Micro-USB Port** | USB 2.0 Device (Gadget) | **Working** | Simultaneous USB Ethernet (SSH) + USB Serial console |
| **Bottom Button & RTC** | Pairing button & CMOS RTC | **Working** | Exposed as standard Linux input key and RTC |
| **HDMI-CEC / Front LED** | ITE `IT8566` MCU | **Detected** | Visible on I2C; no Linux CEC/LED driver yet |
| **HDMI Audio** | Moorefield Display HDMI Audio (`HAD`) | **Working** | Standard ALSA sound card (`FuguHDMI`, 2–8ch `32–192 kHz` PCM, zero firmware blobs needed) |

---

## Getting Started

Full step-by-step instructions (including backing up your stock Android partitions and restoring stock Android at any time) are in **[docs/installation-guide.md](docs/installation-guide.md)**.

You can install in one of two ways:

1. **Quick Install (Signed APT Repo + GitHub-Attested Bootstrap):** Download the one-time open-source U-Boot/initrd bootstrap images from **[GitHub Releases](https://github.com/jay0lee/nexus-player-linux/releases/latest)** — every file is built on `ubuntu-26.04` in [GitHub Actions](.github/workflows/release.yml) and signed with **GitHub SLSA Build Provenance Attestations** (`gh attestation verify <file> --repo jay0lee/nexus-player-linux`). Once booted, all Nexus Player kernel, GPU, Xorg, and audio packages (`fugu-support`, `linux-image-fugu`, `xserver-xorg-video-fugu`) install and update automatically via standard `apt`!
2. **Build from Source:** Use the patches and helper scripts in `u-boot/`, `kernel/`, `open-rogue-fw/`, and `scripts/` to compile everything yourself.

Once the base system is installed, you can keep it as a lean headless server (`~100 MiB` idle RAM) or follow **Step 5** of the [Installation Guide](docs/installation-guide.md#step-5-optional-install-a-lightweight-desktop-environment) to set up a lightweight desktop tailored for `1 GiB` RAM:

- **Labwc (Wayland)** + `waybar` + `fuzzel` + lightweight browser *(recommended — `~165 MiB` idle RAM)*
- **Minimal Lubuntu / LXQt (X11)** accelerated by `xserver-xorg-video-fugu`
- **Minimal Xubuntu / XFCE (X11)** accelerated by `xserver-xorg-video-fugu`

*(The `fugu-support` package also includes `fugu-gui wayland-demo`, `fugu-gui demo`, and `fugu_2d_bench` as hardware verification showcases.)*

> [!NOTE]
> **Proprietary Wi-Fi/Bluetooth Firmware Not Included:** Broadcom `BCM4354` firmware files are proprietary and are not distributed in this repository. The [Installation Guide](docs/installation-guide.md) walks you through extracting them from your own device's stock Android backup.

---

## Documentation

If you want to dive into the technical details behind the port:

- **[Installation Guide](docs/installation-guide.md)** — Unlocking, full eMMC backup, firmware extraction, Ubuntu 26.04 LTS installation, and stock Android recovery.
- **[Boot Architecture & Recovery](docs/architecture.md)** — Boot flow from `droidboot` through U-Boot to Ubuntu, eMMC partition layout, and automatic boot-failure recovery.
- **[U-Boot SFI → ACPI Bridge](docs/acpi-shim.md)** — How U-Boot presents standard ACPI 6.6 tables to mainline Linux kernels (`135/135` `fwts` checks passing).
- **[Ubuntu `7.0` Moorefield Kernel Patches](docs/kernel-patches.md)** — Kernel patches for USB gadget, CPU frequency scaling, watchdog, and CPA-safe module loading.
- **[Benchmarks & Validation](docs/benchmarks.md)** — Thermal curves, CPU/crypto/eMMC/USB benchmarks, and Raspberry Pi performance comparison.
- **[Open-Source PowerVR `G6430` Firmware & Graphics Stack](open-rogue-fw/README.md)** — Open-source GPU firmware, Linux `7.0` Atomic KMS + 2D DRM driver, Xorg driver, Wayland/X11 demos, and graphics benchmarks.

---

## Repository Layout

```text
├── apt/            # Public OpenPGP keyring for the Nexus Player Ubuntu 26.04 APT repo
├── docs/           # Installation guide, architecture, ACPI, kernel & benchmark docs
├── u-boot/         # U-Boot board support, ACPI bridge patch, and defconfig
├── kernel/         # Ubuntu 26.04 Linux 7.0 Moorefield patch and verified .config
├── open-rogue-fw/  # Open-source PowerVR G6430 firmware, KMS/2D driver, Xorg driver & demos
└── scripts/        # Build, Ubuntu .deb / APT repo packaging, and installation helpers
```

---

## Credits & AI Collaboration Disclaimer

This project was engineered, debugged, and validated end-to-end on real ASUS/Google Nexus Player (`fugu`) hardware by the repository owner working collaboratively with **Gemini 4 Carbon** and **Gemini 4 Neon** — covering the U-Boot ACPI bridge, Ubuntu 26.04 LTS (`linux-source-7.0.0`) kernel support, and the open-source PowerVR `G6430` firmware, Atomic KMS display/HDMI-audio driver, and Wayland/X11 graphics stack. Every patch, driver, boot image, and benchmark in this repository was built and verified live on physical hardware.
