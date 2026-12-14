# Ubuntu 26.04 LTS on the ASUS/Google Nexus Player (`fugu`)

Turn a 2014 **ASUS/Google Nexus Player (`fugu`)** into a quiet, fanless **Ubuntu 26.04 LTS (`amd64`)** PC or home server — booting standalone from internal storage with **1080p@60Hz HDMI graphics**, **HDMI audio**, Wi-Fi, Bluetooth, single-cable Micro-USB access, and automatic `apt` updates.

Instead of being stuck on Android 8.0 and a 2014 Linux 3.10 kernel, this project runs standard Ubuntu 26.04 LTS on a **Linux `7.0`** kernel compiled from Ubuntu's kernel source with our Nexus Player hardware patches.

![Nexus Player running Ubuntu 26.04 LTS (Labwc Wayland) at 1080p@60Hz on PowerVR G6430 (Vulkan 1.2 + Zink OpenGL 3.2) with Google Chrome, fastfetch in foot, Yamagi Quake II, and glmark2 3D jellyfish](docs/images/fugu-desktop-3d-hero.png)

---

## What Works

- **Ubuntu 26.04 LTS & Patched Ubuntu `7.0` Kernel:** Built from Ubuntu's official `7.0` kernel source plus our Nexus Player patches, with weekly updates via `sudo apt update && sudo apt upgrade`.
- **1080p@60Hz HDMI 2D/3D Graphics & Audio:** Open-source PowerVR `G6430` (`BVNC 1.72.4.12`) Atomic KMS, 2D `TLA`, and 3D/Compute (`Vulkan 1.2` + `Zink` OpenGL `3.2` / OpenGL ES `3.1`) stack plus HDMI audio, accelerating Wayland (`labwc` `gles2`) and X11 (`EXA`) desktops with a hardware cursor.
- **Standalone Boot & Recovery:** Boots directly from internal `8 GiB` storage, supports normal `sudo reboot`, and automatically falls back to recovery if a bad kernel fails to boot.
- **Full CPU Performance & Thermals:** All 4 Atom cores scale smoothly from `500 MHz` (`~37°C` idle) to `1.83 GHz` (`~55°C` under load) with temperature monitoring.
- **Single-Cable Micro-USB Access:** Plugging into another computer provides USB Ethernet (SSH) and a serial console — handy for headless setups.
- **Standard `x86_64` & Living-Room Features:** 5 GHz Wi-Fi, Bluetooth 4.1, **HDMI-CEC** (`/dev/cec0` TV control & remote keys), **front white LED** control, Intel VT-x (`/dev/kvm`), hardware AES encryption, WireGuard, Docker, and ZRAM swap.

---

## Hardware Support Matrix

| Subsystem | Hardware | Status | Notes |
| :--- | :--- | :---: | :--- |
| **CPU** | Intel Atom Z3560 (4-core `x86_64`) | **Working** | `500 MHz – 1.83 GHz` dynamic scaling |
| **Thermals** | On-die CPU sensors | **Working** | Standard Linux temperature monitoring |
| **Virtualization & Crypto** | Intel VT-x & AES-NI | **Working** | `/dev/kvm` and hardware AES acceleration |
| **Internal Storage** | `8 GiB` eMMC | **Working** | `~5.8 GiB` usable root filesystem |
| **RAM & Swap** | `1 GiB` LPDDR3 | **Working** | `~90 MiB` idle RAM + ZRAM swap |
| **HDMI Display & GPU** | 1080p@60Hz HDMI + PowerVR `G6430` | **Working** | Atomic KMS + HW cursor + 2D `TLA` (`EXA`) + 3D/Compute (`Vulkan 1.2` + `Zink` OpenGL `3.2` / GLES `3.1`) |
| **HDMI Audio** | Intel Moorefield HDMI Audio | **Working** | Standard ALSA audio output |
| **Wi-Fi** | Broadcom `BCM4354` (5 GHz 802.11ac) | **Working** | Uses firmware extracted from your stock Android backup |
| **Bluetooth 4.1** | Broadcom `BCM4354` | **Working** | Uses firmware extracted from your stock Android backup |
| **Micro-USB Port** | USB 2.0 Device (Gadget) | **Working** | Simultaneous USB Ethernet (SSH) + serial console |
| **Bottom Button & RTC** | Pairing button & CMOS clock | **Working** | Standard Linux input key and RTC |
| **Front White LED** | Intel Shady Cove PMIC | **Working** | Standard Linux LED (`/sys/class/leds/fugu:white:status`), brightness, triggers & breathing effects |
| **HDMI-CEC** | ITE `IT8566` MCU | **Working** | Standard Linux `/dev/cec0` & TV remote support (`cec-ctl`, `libcec`, Kodi) |

---

## Getting Started

Full step-by-step instructions — including backing up and restoring stock Android at any time — are in the **[Installation Guide](docs/installation-guide.md)**.

You can install in one of two ways:

1. **Quick Install (Prebuilt Images & APT Repo):** Download the one-time bootstrap images from **[GitHub Releases](https://github.com/jay0lee/nexus-player-linux/releases/latest)** (built automatically from this repo). Once installed, kernel and driver updates are handled through standard `apt`.
2. **Build from Source:** Compile U-Boot, the patched Ubuntu kernel, and the graphics stack yourself using the patches and scripts in this repository.

After installing the base system, you can run it headless (`~100 MiB` idle RAM) or follow **Step 5** of the [Installation Guide](docs/installation-guide.md#step-5-optional-install-a-lightweight-desktop-environment) to add a lightweight desktop suited for `1 GiB` RAM:

- **Labwc (Wayland, shown above)** *(recommended — GPU-accelerated OpenGL ES compositing via Zink/Vulkan, `~190–275 MiB` idle RAM)*
- **Minimal Lubuntu / LXQt (X11)**
- **Minimal Xubuntu / XFCE (X11)**
- **Ubuntu Desktop / GNOME (`ubuntu-desktop-minimal`)** *(works, though tight on `1 GiB` RAM — best treated as a showcase rather than a daily driver)*

> [!NOTE]
> **Wi-Fi/Bluetooth Firmware Not Included:** Proprietary Broadcom `BCM4354` firmware is not distributed in this repository. The [Installation Guide](docs/installation-guide.md) walks you through extracting it from your own device's stock Android backup.

---

## Documentation

For the technical details behind the port:

- **[Installation Guide](docs/installation-guide.md)** — Unlocking, eMMC backup, firmware extraction, Ubuntu 26.04 installation, and stock Android recovery.
- **[Boot Architecture & Recovery](docs/architecture.md)** — Boot flow, partition layout, and automatic boot-failure recovery.
- **[U-Boot SFI → ACPI Bridge](docs/acpi-shim.md)** — How U-Boot exposes standard ACPI tables to mainline Linux kernels.
- **[Ubuntu `7.0` Moorefield Kernel Patches](docs/kernel-patches.md)** — Hardware patches applied on top of Ubuntu's `7.0` kernel source.
- **[Benchmarks & Validation](docs/benchmarks.md)** — PowerVR `G6430` 2D/3D GPU benchmarks, thermals, CPU/crypto/storage/USB results, and Raspberry Pi comparison.
- **[Open-Source PowerVR `G6430` Graphics Stack](open-rogue-fw/README.md)** — Open-source `META2` 2D/3D/Compute firmware, `drm/imagination` kernel bridge, Mesa Series 6 `Vulkan 1.2` patch, and Xorg/Wayland drivers.

---

## Repository Layout

```text
├── apt/            # Public GPG keyring for the Nexus Player APT repository
├── docs/           # Installation guide and technical documentation
├── u-boot/         # U-Boot board support and ACPI bridge patches
├── kernel/         # Ubuntu 7.0 kernel patches and config
├── open-rogue-fw/  # Open-source PowerVR G6430 firmware, display/2D/audio drivers
└── scripts/        # Build, packaging, and installation scripts
```

---

## Credits & AI Collaboration Disclaimer

This project was engineered, debugged, and tested end-to-end on real ASUS/Google Nexus Player (`fugu`) hardware by the repository owner working with **Gemini 4 Carbon** and **Gemini 4 Neon**. Every patch, driver, boot image, and benchmark in this repository was built and verified live on physical hardware.
