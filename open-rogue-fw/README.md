# `open-rogue-fw`: Open-Source PowerVR Rogue META2 Firmware, Linux 7.0 Atomic KMS + 2D DRM Driver & Xorg EXA / Wayland Stack

`open-rogue-fw` is a clean-room, dual MIT/GPLv2 open-source **PowerVR Series6 / Series6XT ("Rogue")** GPU and Intel Moorefield display acceleration stack consisting of:

1. **Bare-Metal META2 (`MTP218`) GPU Firmware (`firmware/`):** Open-source microcontroller firmware (`4.3 KiB` `.ldr` / `12 KiB` mainline `v3` `.fw`) written in standard 32-bit META 2.1 assembly and C (`-mmetac=2.1 -mno-minim`).
2. **Linux `7.0` (`6.18+`) Atomic KMS + `PSB_GTT` + HDMI Audio + 2D `TLA` Kernel Driver (`host-kmod/fugu_rgx_drm.c`, `fugu_rgx_kms.c`, `fugu_hdmi_audio.c`):** Full DRM/KMS/GEM + ALSA driver (`v1.2.0`, `/dev/dri/card0` + `/dev/dri/renderD128` + `fugu_rgxdrmfb` console + ALSA `FuguHDMI` `pcmC0D0p`) replacing `simpledrm` via `aperture_remove_conflicting_devices()`. Simultaneously maps every `drm_gem_shmem` buffer into **both** the PowerVR `G6430` 40-bit BIF MMU (`0x80_00000000+`) and Intel Moorefield's `PSB_GTT` Display MMU (`BGSM = 0x3ff80000`) for zero-copy `60 Hz` VSync page-flipping (`DSPBSURF` `0x7119C`), Moorefield's dedicated `64x64` `ARGB8888` Hardware Cursor Plane (`CURBCNTR` `0x700C0`), **4-descriptor DMA HDMI Audio (`HAD v1` @ `0x69000`, `32–192 kHz` 2–8ch LPCM, zero firmware blobs)**, and hardware PCI-MSI VBlank + audio buffer-done interrupts (`IRQ 110`).
3. **Clean-Room Xorg `21.1+` Atomic KMS + `EXA` 2D Driver (`xorg-driver-fugu/fugu_drv.so` `v1.1.0`):** Binds natively via Xorg `PlatformProbe`/`PciProbe` (`8086:1480`) to `/dev/dri/card0`, driving double-buffered `PSB_GTT` VSync page-flips, Moorefield's `64x64` `ARGB8888` hardware cursor (`drmModeSetCursor` / `drmModeMoveCursor` for both ARGB Xcursor and 2-color core X11 cursors), and batched PowerVR `G6430` `TLA` 2D acceleration (`Solid`, `Copy`, 4-way overlap-safe `Scroll`, all 16 `GX*` ROP4s, and bounded WB-cached CPU fallbacks). Also runs standard **Wayland** compositors (`labwc` / `wlroots` DRM backend, `Xwayland`, `foot`) and generic Xorg `modesetting` out of the box.
4. **1080p Silicon Verification, KMS Page-Flip & Live Demo Suite (`tools/`):**
   - `fugu_2d_bench`: Pixel-exactness validator (`2,073,600` pixels + 4-way overlapping scrolls) and `1920x1080` throughput benchmark.
   - `fugu_kms_test`: Atomic KMS zero-copy `TLA` + `PSB_GTT` `60.0 Hz` VSync page-flip, PCI-MSI VBlank IRQ, and `64x64` hardware cursor validator.
   - `fugu_x11_demo`: Live `60 FPS` X11 hardware 2D showcase exercising offscreen EXA pixmaps, `ROP4` `GXxor` prisms, self-scrolling marquee, `60 Hz` hardware cursor orbit, and real-time GPU/SoC telemetry.

Developed and silicon-verified on a real **ASUS/Google Nexus Player (`fugu`)** running **Ubuntu 26.04 LTS (`linux-source-7.0.0`, `x86_64`)** on the **Intel Atom Z3560 ("Moorefield")** SoC with a 4-cluster **PowerVR G6430 (`BVNC 1.72.4.12`)**.

![Open-source PowerVR G6430 2D Wayland showcase running at 1080p 60 FPS on the Nexus Player](../docs/images/fugu-wayland-demo.png)

---

## Why Clean-Room Open-Source META2 Firmware Matters

Every PowerVR Rogue GPU embeds an internal control processor (**META2 `MTP218`/`MTP219`**, MIPS, or RISC-V on newer cores) that sits between the host OS driver and the GPU's hardware pipelines (`TLA` 2D, `TA`/`3D`, `CDM` compute, `BIF` MMU, and `SLC` cache).

On legacy devices like the Nexus Player (`G6430`, `BVNC 1.72.4.12`), the factory Android 8.0 firmware binary (`rgx.fw.signed.1.72.4.12`, ~200 KiB MiniM code) is locked to a 2014 proprietary DDK ABI (`Linux 3.10`) and was never shipped in `linux-firmware` for mainline `drm/imagination` (`v3` `.fw` container format). Crucially, Moorefield silicon does **not** enforce cryptographic signature checks on META firmware (`SUPPORT_TRUSTED_DEVICE` is disabled in hardware; the `.signed` suffix on Android's file was only an outer container wrapper).

`open-rogue-fw` replaces that black box with readable, auditable C and standard 32-bit META 2.1 assembly (`-mmetac=2.1 -mno-minim`) that compiles with upstream GNU `binutils-2.42` + `gcc-4.2.4` in under a second into a **4.3 KiB `.ldr` image**.

---

## Live Silicon Performance (`G6430` @ `320 MHz`, `1920x1080` 32bpp)

Measured on Nexus Player (`Intel Atom Z3560` + `PowerVR G6430` `BVNC 1.72.4.12`, `Linux 6.18.67-fugu`):

| Workload (`1920x1080` `XRGB8888`, `8.29 MB`/frame) | Hardware `G6430` `TLA` + `PSB_GTT` | Atom Z3560 CPU | Speedup / Result |
| :--- | :---: | :---: | :---: |
| **Atomic KMS Zero-Copy `PSB_GTT` Page-Flip (`fugu_kms_test`)** | **`60.05 FPS` (`16.65 ms/flip`, `0` copy)** | — | **`+60/s` PCI-MSI VBlank IRQs (`IRQ 110`)** |
| **1080p Backbuffer → Live HDMI Scanout (`fugu_2d_bench`)** | **`262.5 FPS` (`4.35 GB/s` R+W)** | `14.6 FPS` (`0.24 GB/s` `/dev/fb0`) | **`18.0x` faster** |
| **1080p Offscreen GEM BO → BO Copy** | **`260.2 FPS` (`4.32 GB/s` R+W)** | `233.4 FPS` (`3.87 GB/s` RAM `memcpy`) | `1.11x` + `~0%` CPU |
| **1080p Solid Fill (`ROP4 = 0xF0F0`)** | **`182.8 FPS` (`1.52 GB/s` write)** | `537.4 FPS` (`4.46 GB/s` L2/RAM `memset`) | Offloaded to GPU |
| **Batched `64x64` UI Fills (`2,000` ops/ioctl)** | **`100,754 rects/sec`** | — | Auto-split across `TLA` kicks |
| **Live 1080p X11 Multi-Window Demo (`fugu_x11_demo` + `xeyes`)** | **`57–60 FPS` (`13,382` 2D ops/s)** | **`14.9%` Z3560 CPU** | Tear-free KMS + `64x64` HW cursor |
| **1080p Fill + `ROP4` XOR + Sprite Pixel Check** | **`0 / 2,073,600` mismatches** | Golden reference | **100% pixel-exact** |
| **4-Way Overlapping Scroll (`TL2BR`/`TR2BL`/`BL2TR`/`BR2TL`)** | **`0 / 262,144` mismatches** | Golden `memmove` | **100% pixel-exact** |

### Live Xorg `21.1.22` (`fugu_drv.so` `EXA`) `x11perf` Results (`1920x1080` Depth 24 / 32bpp)

- **`Copy 500x500 from pixmap to window`:** **`1,030 – 1,190 / sec`**
- **`Copy 500x500 from window to window`:** **`798 / sec`**
- **`Scroll 500x500 pixels`:** **`679 – 813 / sec`**
- **`500x500 solid rectangle`:** **`417 – 500 / sec`**
- **`80-char antialiased Xft text line (Charter 10)`:** **`28,700 – 41,900 chars/sec`** (WB-cached `drm_gem_shmem` VRAM pool + bounded `PrepareAccess`/`FinishAccess` cache synchronization)

---

## Repository Layout

```text
open-rogue-fw/
├── Makefile                        # Multi-profile META2 firmware build system
├── configs/
│   ├── bvnc_1_72_4_12.mk           # PowerVR G6430 (Intel Moorefield: Nexus Player, ZenFone 2)
│   └── bvnc_4_40_2_51.mk           # PowerVR GX6250 (MediaTek MT8173/MT8176: Chromebook R13)
├── include/uapi/
│   └── fugu_rgx_drm.h              # Linux DRM UAPI header (GEM BOs, VBlank IRQs, 2D TLA submit)
├── firmware/
│   ├── arch/metag/
│   │   ├── bootldr.S               # Position-independent META2 _bootldr_conf trampoline
│   │   ├── start.S                 # Thread 0 stack init (grows UPWARD!), .bss clear, halt loop
│   │   ├── meta_io.h               # Atomic 32/64-bit RGX CR & META register I/O, fences, IRQs
│   │   └── linker.ld               # META2 SegMMU linker script (code @ 0x40000000, data @ 0x38880000)
│   ├── include/
│   │   ├── open_rogue_fwif.h       # Clean-room Host <-> Firmware KCCB & telemetry ABI
│   │   ├── rogue_cr.h              # PowerVR Rogue CR, BIF MMU, SLC, TLA, and META register defs
│   │   └── rogue_tla_csb.h         # Header-only 64-bit 2D TLA Control Stream (CSB) packet builder
│   └── src/
│       ├── main.c                  # Bare-metal META2 firmware init, KCCB dispatcher, trace ring
│       └── tla_2d.c                # Hardware 2D TLA command-stream submission & fault handling
├── host-kmod/
│   ├── Makefile                    # Out-of-tree Linux 7.0 (6.18+) kernel module build
│   ├── fugu_rgx_drv.h              # Shared driver state & Moorefield VDC / PSB_GTT register defs
│   ├── fugu_rgx_drm.c              # Persistent Linux 7.0 DRM/GEM + unified BIF/GTT + 2D TLA driver
│   ├── fugu_rgx_kms.c              # Atomic KMS CRTC, Primary & 64x64 Cursor planes, PCI-MSI VBlank IRQ
│   ├── fugu_hdmi_audio.c           # Moorefield HAD v1 (0x69000) 4-ring-buffer ALSA PCM HDMI audio driver
│   ├── fugu_led.c                  # Shady Cove PMIC front white LED driver (/sys/class/leds/fugu:white:status)
│   ├── fugu_it8566_cec.c           # ITE IT8566 I2C HDMI-CEC driver (/dev/cec0 + RC remote support)
│   └── moorefield_pwr.c/.h         # Intel Moorefield P-Unit IOSF-MBI & GFX_WRAPPER power driver
├── tools/
│   ├── Makefile                    # Build for userspace KMS, 2D validation & live showcase suite
│   ├── fugu_2d_bench.c             # 1920x1080 pixel-exactness, scroll & HDMI throughput benchmark
│   ├── fugu_kms_test.c             # Atomic KMS zero-copy PSB_GTT 60 Hz flip & 64x64 HW cursor test
│   ├── fugu_wayland_demo.c         # Native Wayland (xdg-shell + zero-copy PRIME GEM) 60 FPS TLA showcase
│   └── fugu_x11_demo.c             # Live 60 FPS X11 EXA 2D + ROP4 XOR + HW cursor showcase
├── xorg-driver-fugu/
│   ├── Makefile                    # Xorg 21.1+ Atomic KMS + EXA video driver build & installer
│   ├── 20-fugu-rgx.conf            # Xorg OutputClass / Device configuration (PCI 8086:1480, card0)
│   ├── asound-fugu.conf            # Default ALSA plug config (/etc/asound.conf -> FuguHDMI S24_LE)
│   ├── fugu-gui                    # Launcher for X11 Openbox, 60 FPS Demo, or Wayland (labwc + foot)
│   └── src/fugu_drv.c              # Clean-room Xorg KMS + 64x64 HW Cursor + EXA 2D driver (v1.1.0)
└── scripts/
    ├── build_metag_toolchain.sh    # Automated GNU binutils-2.42 + gcc-4.2.4 metag-elf builder
    └── meta_ldr.py                 # META .ldr parser/packager + mainline drm/imagination v3 .fw writer
```

---

## Prebuilt Open-Source Packages (APT Repository & GitHub Releases)

Every binary in this stack is 100% open-source (Dual MIT/GPLv2), built on `ubuntu-26.04` in GitHub Actions with SLSA Build Provenance Attestations, and published to both our **GPG-signed Ubuntu 26.04 APT repository** and **[GitHub Releases (`latest`)](https://github.com/jay0lee/nexus-player-linux/releases/latest)**:

- **`fugu-support` / `linux-image-fugu` / `xserver-xorg-video-fugu`** — Install directly via `apt` (`sudo apt install fugu-support`) and stay updated automatically on weekly Ubuntu `7.0` kernel releases via `sudo apt update && sudo apt upgrade`.
- **`open-rogue-fw-1.72.4.12.ldr` / `rogue_1.72.4.12_v1.fw` / `open_rogue_fw_ldr_blob.h`** — Standalone compiled META2 firmware artifacts in GitHub Releases. If you want to compile `host-kmod` against a custom kernel **without** building the `metag-elf` cross-toolchain, drop `open_rogue_fw_ldr_blob.h` into `open-rogue-fw/build/1_72_4_12/` and skip straight to Step 2 below.

---

## Building & Running From Source

### 1. Build the Open-Source `metag-elf` Cross-Toolchain & Firmware

```bash
./scripts/build_metag_toolchain.sh "$HOME/opt/metag-elf"
export PATH="$HOME/opt/metag-elf/bin:$PATH"

make PROFILE=1_72_4_12          # PowerVR G6430 (Nexus Player)
make PROFILE=4_40_2_51          # PowerVR GX6250 (MT8173)
```

### 2. Build & Load the Linux `7.0` (`6.18+`) Atomic KMS + 2D `TLA` Driver (`fugu_rgx_drm.ko`)

```bash
make -C host-kmod KDIR=/path/to/linux-source-7.0.0
```

Install and load on the Nexus Player (pass `enable_kms=0` only if you want legacy `simpledrm` render-only mode):

```bash
sudo install -d /lib/modules/$(uname -r)/extra
sudo install -m 0644 fugu_rgx_drm.ko /lib/modules/$(uname -r)/extra/
sudo depmod -a
sudo modprobe fugu_rgx_drm
echo fugu_rgx_drm | sudo tee /etc/modules-load.d/fugu-rgx.conf
```

`dmesg` confirms `simpledrm` handoff, `/dev/dri/card0` (`HDMI-A-1`), `/dev/dri/renderD128`, `fugu_rgxdrmfb` (`/dev/fb0`), and PCI-MSI `IRQ 110`:

```text
[drm] Initialized fugu_rgx 1.1.0 for 0000:00:02.0 on minor 0
fugu_rgx 0000:00:02.0: [drm] fb0: fugu_rgxdrmfb frame buffer device
fugu_rgx 0000:00:02.0: PowerVR G6430 2D TLA + Atomic KMS ready (CORE=0x00000000_011b040c REV=0x00014800 KMS=1 IRQ=110 scanout=1920x1080@0x3f700000 GTT=0x3ff80000 pipe=1)
```

### 3. Run the `1920x1080` 2D & Atomic KMS Verification Suites

```bash
make -C tools
sudo install -m 0755 tools/fugu_2d_bench tools/fugu_kms_test tools/fugu_x11_demo /usr/local/bin/
sudo fugu_2d_bench      # 1080p pixel-exactness + 262.5 FPS throughput
sudo fugu_kms_test      # 60.05 FPS zero-copy PSB_GTT VSync flips + 64x64 HW cursor + VBlank IRQs
```

### 4. Launch Hardware-Accelerated X11 (`EXA` + KMS) or Native Wayland (`labwc`)

```bash
make -C xorg-driver-fugu
sudo make -C xorg-driver-fugu install

sudo fugu-gui start         # Launches hardware-accelerated Xorg :0 + Openbox + xterm on HDMI
sudo fugu-gui demo          # Launches live 60 FPS X11 G6430 2D TLA + 64x64 HW cursor showcase
sudo fugu-gui wayland       # Launches native Wayland stacking compositor (labwc + foot) on card0
sudo fugu-gui wayland-demo  # Launches live 60 FPS Native Wayland + PRIME G6430 2D TLA showcase
sudo fugu-gui status
sudo fugu-gui stop          # Cleanly stops X11 or Wayland and restores the KMS fbcon console
```

---

## Key Hardware & Architecture Notes for Porters

1. **META2 Stack Grows UPWARD:** Unlike almost all modern ISAs, the META `A0StP` stack pointer increments (`++`) on push and decrements (`--`) on pop. `start.S` initializes `A0StP` at `0x3888C000`, growing upward toward `0x3888E000`.
2. **Standard 32-Bit META 2.1 Mode (`T0PRIVEXT = 0`):** Stock firmware sets `META_CR_TXPRIVEXT_MINIM_EN` (`0x80`) for 16/32-bit MiniM variable-length encoding, which upstream GNU `binutils` does not assemble. Clearing `META_CR_T0PRIVEXT` to `0` runs Thread 0 in native 32-bit META 2.1 mode (`-mmetac=2.1 -mno-minim`) with full hardware performance.
3. **Atomic 64-Bit RGX CR Accesses (`GETL`/`SETL`) & No `FBCDC` on `1.72.4.12`:** Wide 64-bit Rogue configuration registers mapped in META's `0x02000000` window (such as `RGX_CR_CLK_CTRL`, `RGX_CR_SOFT_RESET`, `RGX_CR_BIF_CAT_BASE_INDEX`, and `RGX_CR_TLA_CMD_STREAM` at `0x0188`) **must** be accessed with single 64-bit `GETL`/`SETL` instructions, whereas 32-bit pulse registers like `RGX_CR_TLA_START_CMD_STREAM` (`0x0180`) **must** be written with 32-bit `SETD`. `G6430` (`1.72.4.12`) omits `FBCDC`; do not touch `0x1610`/`0x1618`.
4. **2D `TLA` BIF Fence Page, Read-After-Write CSB Coherency, Overlap Scan Order & SLC Routing:**
   - Rogue `TLA` `FENCE` (`0xE << 60`) and `FLUSH` (`0xF << 60`) CSB packets emit a hardware BIF write-fence (`TAG_ID = 1`, `TAG_SB = 2`) to GPU VA `0x00_00000000`, so Page Catalogue 0 must always map a valid 4 KiB scratch page at `0x00_00000000`.
   - `FENCE` (`0xE << 60`) orders writes between consecutive ops, while `FLUSH` (`0xF << 60` + `SLC_FLUSH_INVAL`) is required whenever a subsequent op reads back from a surface written earlier in the same batch (e.g. destination-readback `ROP4` `GXxor` `0x5A5A` or render-to-pixmap-then-blit). `fugu_ioctl_tla_submit` automatically splits CSBs on true read-after-write surface hazards while keeping write-only batches coalesced.
   - Self-overlapping `TLA` copies select scan order via bits `[9:8]` of `BLIT_CTRL` word 0 (`0x000` `TL2BR`, `0x100` `BR2TL`, `0x200` `TR2BL`, `0x300` `BL2TR`) with start coordinates adjusted to `(x + w - 1)` / `(y + h - 1)` along any reversed axis (`rogue_tla_emit_copy_ordered`).
   - On Intel Moorefield (`Anniedale`), `GFX_WRAPPER` leaves `GBYPASSENABLE_SW` disabled for graphics engines; all TLA surfaces and CSBs must be mapped **cached through the 256 KiB SLC** (`RGX_MMU_PTE_VALID` without `RGX_MMU_PTE_SLC_BYPASS`) and synchronized via `RGX_CR_SLC_CTRL_FLUSH_INVAL` + host `clflush_cache_range()` on WB-cached `drm_gem_shmem` pages.
5. **Unified `G6430` BIF MMU + Intel Moorefield `PSB_GTT` Atomic KMS Architecture:**
   - Moorefield PCI `00:02.0` exposes stolen RAM base at PCI config `0x5C` (`BSM = 0x3f700000`) and the `512 KiB` Display GTT table at `0x70` (`BGSM = 0x3ff80000`, 32-bit PTE `(pfn << 12) | 0x1`).
   - Mapping every `fugu_gem_object` at page slot `N` (`2560..32767`) into **both** `G6430` BIF VA `0x80_00000000 + (N << 12)` and `PSB_GTT` offset `(N << 12)` lets `PIPEB` (`DSPBSURF` `0x7119C`) scan out any GPU-rendered GEM buffer directly from system DRAM with **zero copy**, while `CURBCNTR` (`0x700C0`, mode `(1 << 28) | 0x27`), `CURBBASE` (`0x700C4`), and sign-magnitude `CURBPOS` (`0x700C8`) composite a `64x64` `ARGB8888` hardware cursor in real time and `PIPEBSTAT` (`0x71024`) / `PSB_INT_IDENTITY_R` (`0x20A4` `BIT(4)`) deliver `60.0 Hz` PCI-MSI VBlank interrupts.

---

## License

All source files, scripts, and headers in `open-rogue-fw` are clean-room implementations dual-licensed under **MIT OR GPL-2.0-only** (`SPDX-License-Identifier: GPL-2.0-only OR MIT`), matching upstream Linux `drivers/gpu/drm/imagination/`.
