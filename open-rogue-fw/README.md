# `open-rogue-fw`: Open-Source PowerVR Rogue META2 Firmware, Linux 7.0 2D/3D/Compute DRM Driver, Mesa Series 6 Vulkan 1.2 & Wayland / Xorg Stack

`open-rogue-fw` is a clean-room, dual MIT/GPLv2 open-source **PowerVR Series 6 / Series 6XT ("Rogue")** 2D, 3D, Compute, and Intel Moorefield Atomic KMS + HDMI Audio graphics stack consisting of:

1. **Bare-Metal META2 (`MTP218`) 2D/3D/Compute GPU Firmware (`firmware/`):** Open-source microcontroller firmware (`11.2 KiB` `.ldr` / `16 KiB` mainline `v3` `.fw`) written in standard 32-bit META 2.1 assembly and C (`-mmetac=2.1 -mno-minim`). Drives all four PowerVR `G6430` hardware engines directly:
   - **2D `TLA`** (`tla_2d.c`): Hardware 2D blits, solid fills, `ROP4` raster ops, and 4-way overlap-safe scrolling.
   - **3D Geometry (`TA`/`VDM`/`TE`/`PM`) & Fragment (`ISP`/`TSP`/`USC`/`TPU`/`PBE`)** (`gpu_3d.c`): Full tile-based deferred rendering (`OPEN_ROGUE_CMD_GEOM_EXEC`, `OPEN_ROGUE_CMD_FRAG_EXEC`, `OPEN_ROGUE_CMD_GEOM_RESUME`), hardware Parameter Manager (`PM`) freelists + OOM pause/resume, Series 6 `CSRM` shared-register partitioning, and Dust power management (`OPEN_ROGUE_CMD_INIT_3D` / `fw_deinit_3d`).
   - **Compute (`CDM`) & Transfer Queue (`TQ` 3D)** (`gpu_3d.c`): Vulkan compute dispatches (`OPEN_ROGUE_CMD_CDM_EXEC`) and 3D transfer/blit passes (`OPEN_ROGUE_CMD_TQ3D_EXEC`).
2. **Linux `7.0` (`6.18+`) Atomic KMS + `PSB_GTT` + `drm/imagination` 3D/Compute + 2D `TLA` + HDMI Audio Driver (`host-kmod/`):** Unified DRM/KMS/GEM + ALSA driver (`fugu_rgx_drm.ko` `v1.2.0`, `/dev/dri/card0` + `/dev/dri/renderD128` + `fugu_rgxdrmfb` + ALSA `FuguHDMI` `pcmC0D0p`):
   - Implements the upstream **`drm/imagination` (`pvr_drm.h` `v1.0`) UAPI** (`DEV_QUERY`, `CREATE_BO`, `GET_BO_MMAP_OFFSET`, `CREATE_VM_CONTEXT`, `VM_MAP`/`VM_UNMAP`, `CREATE_CONTEXT`, `CREATE_FREE_LIST`, `CREATE_HWRT_DATASET`, `SUBMIT_JOBS`) alongside our **`fugu_rgx_drm.h` ABI v2** 2D `TLA` ioctls on a single DRM device.
   - Maps `drm_gem_shmem` buffers simultaneously into **per-process 40-bit Rogue BIF MMU page tables** (Page Catalogue `1..7` for 3D/Compute VMs, PC `0` `0x80_00000000+` for KMS/2D) and **Intel Moorefield's `PSB_GTT` Display MMU** (`BGSM = 0x3ff80000`) for zero-copy `1920x1080@60Hz` HDMI scanout (`DSPBSURF` `0x7119C`), `64x64` `ARGB8888` hardware cursor (`CURBCNTR` `0x700C0`), `drm_syncobj` timeline/binary fences, `200–533 MHz` P-Unit GPU clock scaling (`gpu_freq_mhz`), and 4-ring DMA **HDMI Audio (`HAD v1` @ `0x69000`)**.
3. **Mesa Series 6 `PowerVR` Vulkan `1.2` Patch (`mesa/0001-pvr-g6430-series6-support.patch`):** Clean MIT patch (`24` files) adding `PowerVR G6430` (`BVNC 1.72.4.12`) device info, Series 6 `PDS` / `USC` (`PCO`) compiler lowering, `CSRM` / `ISP` / `TPU` / `PBE` hardware support, and `fugu_rgx` winsys binding to Mesa's `imagination` Vulkan `1.2.370` ICD (`libvulkan_powervr_mesa.so`), enabling hardware-accelerated **OpenGL `3.2` and OpenGL ES `3.1` via Mesa `Zink`**.
4. **Clean-Room Xorg `21.1+` `EXA` 2D Driver (`xorg-driver-fugu/fugu_drv.so`) & 1080p Verification Suite (`tools/`):** Native Xorg Atomic KMS + `EXA` 2D acceleration, `fugu-gui` session launcher (`wayland`, `wayland-3d`, `wayland-demo`, `start`, `demo`), `fugu_2d_bench`, `fugu_kms_test`, `fugu_wayland_demo`, and `fugu_x11_demo`.

Developed and silicon-verified on a real **ASUS/Google Nexus Player (`fugu`)** running **Ubuntu 26.04 LTS (`linux-source-7.0.0`, `x86_64`)** on the **Intel Atom Z3560 ("Moorefield")** SoC with a 4-cluster **PowerVR G6430 (`BVNC 1.72.4.12`)**.

![Live 1920x1080 Wayland 3D desktop on PowerVR G6430 running labwc (gles2), vulkaninfo in foot, vkcube, and es2gears_wayland](../docs/images/fugu-wayland-3d.png)

---

## Why Clean-Room Open-Source META2 Firmware Matters

Every PowerVR Rogue GPU embeds an internal control processor (**META2 `MTP218`/`MTP219`**, MIPS, or RISC-V on newer cores) that sits between the host OS driver and the GPU's hardware pipelines (`TLA` 2D, `TA`/`3D`, `CDM` compute, `BIF` MMU, and `SLC` cache).

On legacy devices like the Nexus Player (`G6430`, `BVNC 1.72.4.12`), the factory Android 8.0 firmware binary (`rgx.fw.signed.1.72.4.12`, ~200 KiB MiniM code) is locked to a 2014 proprietary DDK ABI (`Linux 3.10`) and was never shipped in `linux-firmware` for mainline `drm/imagination` (`v3` `.fw` container format). Crucially, Moorefield silicon does **not** enforce cryptographic signature checks on META firmware (`SUPPORT_TRUSTED_DEVICE` is disabled in hardware; the `.signed` suffix on Android's file was only an outer container wrapper).

`open-rogue-fw` replaces that black box with readable, auditable C and standard 32-bit META 2.1 assembly (`-mmetac=2.1 -mno-minim`) that compiles with upstream GNU `binutils-2.42` + `gcc-4.2.4` in under a second into an **`11.2 KiB` `.ldr` image** (`16.0 KiB` `v3` `.fw`).

---

## Live Silicon Performance (`G6430` @ `533 MHz` & `200 MHz`, `Linux 7.0.14-48-fugu`)

### 3D `Vulkan 1.2` + `Zink` OpenGL ES `3.1` (`glmark2-es2-wayland --off-screen` & `es2gears_wayland`)

| Benchmark / Scene (`800x600`) | `G6430` @ `533 MHz` | `G6430` @ `200 MHz` | Atom Z3560 CPU (`llvmpipe`) | `533 MHz` GPU vs CPU |
| :--- | :---: | :---: | :---: | :---: |
| **`glmark2` Overall Score** | **`72`** (`~25%` CPU) | **`69`** (`~19%` CPU) | `33` (`41–87%` CPU) | **`2.18×` higher score** |
| **`[bump] bump-render=high-poly`** | **`39 FPS`** (`21%` CPU) | `25 FPS` (`11%` CPU) | `10 FPS` (`41%` CPU) | **`3.90×` faster** |
| **`[shading] shading=phong`** | **`55 FPS`** (`23%` CPU) | `39 FPS` (`13%` CPU) | `17 FPS` (`54%` CPU) | **`3.24×` faster** |
| **`[effect2d] kernel=3x3`** | **`59 FPS`** (`23%` CPU) | `36 FPS` (`19%` CPU) | `20 FPS` (`84%` CPU) | **`2.95×` faster** (`3.7×` lower CPU) |
| **`[conditionals] fragment-steps=5`** | **`90 FPS`** (`27%` CPU) | `82 FPS` (`23%` CPU) | `33 FPS` (`65%` CPU) | **`2.73×` faster** |
| **`[shading] shading=gouraud`** | **`69 FPS`** (`25%` CPU) | `63 FPS` (`16%` CPU) | `26 FPS` (`46%` CPU) | **`2.65×` faster** |
| **`[loop] fragment-steps=5`** | **`90 FPS`** (`27%` CPU) | `83 FPS` (`23%` CPU) | `35 FPS` (`64%` CPU) | **`2.57×` faster** |
| **`[build] use-vbo=true`** | **`85 FPS`** (`27%` CPU) | `89 FPS` (`20%` CPU) | `44 FPS` (`49%` CPU) | **`1.93×` faster** |
| **`[texture] default`** | **`103–150 FPS`** (`26%` CPU) | **`150 FPS`** (`26%` CPU) | `93 FPS` (`87%` CPU) | **`1.61×` faster** (`3.3×` lower CPU) |
| **`es2gears_wayland` (live 1080p HDMI `labwc`)** | **`59.94 FPS`** (`60 Hz` VSync) | **`59.46 FPS`** | `54.60 FPS` | Locked `60 Hz` + GPU desktop |

### 2D `TLA` & Atomic KMS (`1920x1080` `XRGB8888`, `8.29 MB`/frame)

| Workload (`1920x1080` 32bpp) | `G6430` @ `533 MHz` | `G6430` @ `200 MHz` | Atom Z3560 CPU | Speedup / Result |
| :--- | :---: | :---: | :---: | :--- |
| **Atomic KMS Zero-Copy `PSB_GTT` Page-Flip (`fugu_kms_test`)** | **`60.05 FPS` (`16.65 ms`)** | **`60.05 FPS`** | — | **`+60/s` PCI-MSI VBlank IRQs** |
| **1080p Backbuffer → Live HDMI Scanout (`fugu_2d_bench`)** | **`362.8 FPS` (`6.02 GB/s`)** | `309.3 FPS` (`5.13 GB/s`) | `9.0–14.9 FPS` (`/dev/fb0`) | **`24.3× – 40.3×` faster** |
| **1080p Offscreen GEM BO → BO Copy** | **`358.8 FPS` (`5.95 GB/s`)** | `308.0 FPS` (`5.11 GB/s`) | `159–212 FPS` (`memcpy`) | **`1.69× – 2.25×` faster** + `~0%` CPU |
| **1080p Solid Fill (`ROP4 = 0xF0F0`)** | **`384.3 FPS` (`3.19 GB/s`)** | `330.5 FPS` (`2.74 GB/s`) | `549.5 FPS` (`memset`) | Offloaded to GPU |
| **Batched `64x64` UI Fills (`2,000` ops/ioctl)** | **`127,673 rects/s` (`0.52 GPix/s`)** | `120,096 rects/s` (`0.49 GPix/s`) | — | Auto-split across `TLA` kicks |
| **1080p Fill + `ROP4` XOR + 4-Way Overlap Check** | **`0 / 2,073,600` mismatches** | **`0 / 2,073,600` mismatches** | Golden reference | **100% pixel-exact** |

---

## Repository Layout

```text
open-rogue-fw/
├── Makefile                        # Multi-profile META2 firmware build system
├── configs/
│   ├── bvnc_1_72_4_12.mk           # PowerVR G6430 (Intel Moorefield: Nexus Player, ZenFone 2)
│   └── bvnc_4_40_2_51.mk           # PowerVR GX6250 (MediaTek MT8173/MT8176: Chromebook R13)
├── include/uapi/
│   └── fugu_rgx_drm.h              # Linux DRM UAPI header (ABI v2 2D TLA + KMS GEM helpers)
├── firmware/
│   ├── arch/metag/
│   │   ├── bootldr.S               # Position-independent META2 _bootldr_conf trampoline
│   │   ├── start.S                 # Thread 0 stack init (grows UPWARD!), .bss clear, halt loop
│   │   ├── meta_io.h               # Atomic 32/64-bit RGX CR & META register I/O, fences, IRQs
│   │   └── linker.ld               # META2 SegMMU linker script (code @ 0x40000000, data @ 0x38880000)
│   ├── include/
│   │   ├── open_rogue_fwif.h       # Clean-room Host <-> Firmware KCCB & 3D/CDM/TQ job ABI
│   │   ├── rogue_cr.h              # PowerVR Rogue CR, BIF MMU, SLC, TLA, TA/3D/CDM & META defs
│   │   └── rogue_tla_csb.h         # Header-only 64-bit 2D TLA Control Stream (CSB) packet builder
│   └── src/
│       ├── main.c                  # Bare-metal META2 firmware init, KCCB dispatcher, trace ring
│       ├── tla_2d.c                # Hardware 2D TLA command-stream submission & fault handling
│       └── gpu_3d.c                # 3D (TA/VDM/ISP/PBE), Compute (CDM), 3D TQ, PM OOM & Dust power
├── host-kmod/
│   ├── Makefile                    # Out-of-tree Linux 7.0 (6.18+) kernel module build
│   ├── fugu_rgx_drv.h              # Shared driver state & Moorefield VDC / PSB_GTT register defs
│   ├── fugu_rgx_drm.c              # Persistent Linux 7.0 DRM/GEM + unified BIF/GTT + 2D TLA driver
│   ├── fugu_rgx_pvr.c/.h           # Upstream drm/imagination v1.0 UAPI bridge (VMs, HWRT, syncobjs)
│   ├── fugu_rgx_kms.c              # Atomic KMS CRTC, Primary & 64x64 Cursor planes, PCI-MSI VBlank IRQ
│   ├── fugu_hdmi_audio.c           # Moorefield HAD v1 (0x69000) 4-ring-buffer ALSA PCM HDMI audio driver
│   ├── fugu_led.c                  # Shady Cove PMIC front white LED driver (/sys/class/leds/fugu:white:status)
│   ├── fugu_it8566_cec.c           # ITE IT8566 I2C HDMI-CEC driver (/dev/cec0 + RC remote support)
│   └── moorefield_pwr.c/.h         # Intel Moorefield P-Unit IOSF-MBI power & 200-533 MHz DVFS driver
├── mesa/
│   └── 0001-pvr-g6430-series6-support.patch # MIT Series 6 G6430 Vulkan 1.2 patch for Mesa imagination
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
│   ├── fugu-gui                    # Launcher for Wayland 3D/2D (labwc + Zink/Vulkan) & X11 EXA
│   └── src/fugu_drv.c              # Clean-room Xorg KMS + 64x64 HW Cursor + EXA 2D driver (v1.1.0)
└── scripts/
    ├── build_metag_toolchain.sh    # Automated GNU binutils-2.42 + gcc-4.2.4 metag-elf builder
    └── meta_ldr.py                 # META .ldr parser/packager + mainline drm/imagination v3 .fw writer
```

---

## Prebuilt Open-Source Packages (APT Repository & GitHub Releases)

Every binary in this stack is 100% open-source (Dual MIT/GPLv2 for firmware/kernel/Xorg, MIT for Mesa), built on `ubuntu-26.04` in GitHub Actions with SLSA Build Provenance Attestations, and published to both our **GPG-signed Ubuntu 26.04 APT repository** and **[GitHub Releases (`latest`)](https://github.com/jay0lee/nexus-player-linux/releases/latest)**:

- **`fugu-support` / `linux-image-fugu` / `xserver-xorg-video-fugu`** — Install directly via `apt` (`sudo apt install fugu-support`). Ships the Silvermont-safe `libvulkan_powervr_mesa.so` (`fugu_powervr_icd.x86_64.json`), configures `VK_ICD_FILENAMES` + `MESA_LOADER_DRIVER_OVERRIDE=zink` system-wide, installs `rogue_1.72.4.12_v1.fw`, and stays updated automatically on weekly Ubuntu `7.0` kernel releases.
- **`open-rogue-fw-1.72.4.12.ldr` / `rogue_1.72.4.12_v1.fw` / `open_rogue_fw_ldr_blob.h`** — Standalone compiled META2 firmware artifacts in GitHub Releases.

---

## Building & Running From Source

### 1. Build the Open-Source `metag-elf` Cross-Toolchain & Firmware

```bash
./scripts/build_metag_toolchain.sh "$HOME/opt/metag-elf"
export PATH="$HOME/opt/metag-elf/bin:$PATH"

make PROFILE=1_72_4_12          # PowerVR G6430 (Nexus Player)
make PROFILE=4_40_2_51          # PowerVR GX6250 (MT8173)
```

### 2. Build & Load the Linux `7.0` (`6.18+`) 2D/3D/Compute + KMS Driver (`fugu_rgx_drm.ko`)

```bash
make -C host-kmod KDIR=/path/to/linux-source-7.0.0
sudo install -d /lib/firmware/powervr /lib/modules/$(uname -r)/extra
sudo install -m 0644 build/1_72_4_12/rogue_1.72.4.12_v1.fw /lib/firmware/powervr/
sudo install -m 0644 host-kmod/fugu_rgx_drm.ko /lib/modules/$(uname -r)/extra/
sudo depmod -a && sudo update-initramfs -u
```

`dmesg` confirms `533 MHz` clock init, 3D/Compute unit handshake (`hs=0x3`), `/dev/dri/card0`, `/dev/dri/renderD128`, `fugu_rgxdrmfb`, and `HAD v1` HDMI audio:

```text
fugu_rgx 0000:00:02.0: PowerVR G6430 clock set to 533 MHz (requested 533 MHz)
fugu_rgx 0000:00:02.0: PowerVR G6430 3D/Compute units initialized (hs=0x3 pds=0xda00000000 usc=0xe000000000)
[drm] Initialized fugu_rgx 1.2.0 for 0000:00:02.0 on minor 0
fugu_rgx 0000:00:02.0: [drm] fb0: fugu_rgxdrmfb frame buffer device
fugu_rgx 0000:00:02.0: Moorefield HAD v1 HDMI Audio registered (ALSA card 0: Nexus Player HDMI)
fugu_rgx 0000:00:02.0: Moorefield KMS=1 + PowerVR G6430 2D/3D/Compute ready (CORE=0x00000000_011b040c GTT@0x3ff80000 stolen@0x3f700000 pipe=1 irq=111)
```

### 3. Build the Silvermont-Safe Mesa `PowerVR` Vulkan `1.2` ICD

```bash
ISA_FLAGS="-march=x86-64 -mtune=silvermont -mno-avx -mno-avx2 -mno-bmi -mno-bmi2"
git clone https://gitlab.freedesktop.org/mesa/mesa.git mesa-src
git -C mesa-src checkout e925789d72dfd3ea553630a49d0a7be9cb3c8211
git -C mesa-src apply ../open-rogue-fw/mesa/0001-pvr-g6430-series6-support.patch

CFLAGS="$ISA_FLAGS" CXXFLAGS="$ISA_FLAGS" meson setup mesa-build mesa-src \
  -Dplatforms=x11,wayland -Dvulkan-drivers=imagination -Dgallium-drivers= \
  -Dglx=disabled -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false \
  -Dllvm=enabled -Dshared-llvm=enabled -Dshader-cache=enabled -Dzstd=enabled \
  -Dbuild-tests=false -Dprefix=/usr -Dlibdir=lib/x86_64-linux-gnu -Dbuildtype=release
ninja -C mesa-build src/imagination/vulkan/libvulkan_powervr_mesa.so
```

### 4. Launch GPU-Accelerated Wayland 3D (`Vulkan` + `Zink`) or X11 (`EXA`)

```bash
sudo fugu-gui wayland       # Launches GPU-accelerated Wayland (labwc gles2/Zink + foot) on HDMI
sudo fugu-gui wayland-3d    # Launches live 3D Vulkan (vkcube) + OpenGL ES (es2gears_wayland) showcase
sudo fugu-gui wayland-demo  # Launches live 60 FPS Native Wayland + PRIME G6430 2D TLA showcase
sudo fugu-gui start         # Launches hardware-accelerated Xorg :0 (EXA 2D) + Openbox + xterm
sudo fugu-gui demo          # Launches live 60 FPS X11 G6430 2D TLA + 64x64 HW cursor showcase
sudo fugu-gui stop          # Cleanly stops Wayland or X11 and restores the KMS fbcon console
```

---

## Key Hardware & Architecture Notes for Series 6 (`G6430`) Porters

1. **META2 Stack Grows UPWARD & Native 32-Bit META 2.1 Mode (`T0PRIVEXT = 0`):** META `A0StP` increments (`++`) on push (`start.S` places `A0StP` at `0x3888C000`). Clearing `META_CR_T0PRIVEXT` runs Thread 0 in standard 32-bit META 2.1 mode (`-mmetac=2.1 -mno-minim`), avoiding proprietary 16/32-bit MiniM encodings.
2. **Series 6 `G6430` 20-Line `CSRM` Coefficient Pool & 3 USC Pixel Output Partitions:** Unlike Series 6XT (`GX6250`, 24 `CSRM` lines / 4 pixel partitions), `G6430` (`BVNC 1.72.4.12`) has `1280 * 4 * 4` dwords = **20 `CSRM` lines** (`0x18C0..0x18E0` = `0x007FC000`) and **3 USC pixel output partitions** (`enable_4th_partition = false`, `partition_mask = 0x7`). Enabling a 4th pixel partition causes multi-tile (`>= 4` tiles) fragment passes to corrupt vertex/varying coefficients and trigger BIF page faults.
3. **Series 6 USC `TST` Opcode Limit (`tst_op` `0..5` Only):** Series 6 Rogue `USC` hardware only implements `TST` `tst_op` `0..5` (`ZERO`, `GZ`, `GEZ`, `CARRY`, `EQUAL`, `GREATER`). Opcodes `6` (`GEQUAL`) and `7` (`NOTEQUAL` — added in later Rogue revisions) unconditionally evaluate to `TRUE` on `G6430` silicon, which breaks `Zink`'s IEEE-754 NaN check (`fneu(x, x)`) inside `max()`/`clamp()`. `0001-pvr-g6430-series6-support.patch` lowers `GEQUAL` and `NOTEQUAL` in `pco_trans_nir.c` using `EQUAL` and `GREATER` while preserving exact IEEE-754 `F32` unordered NaN semantics.
4. **Series 6 `CR_ISP_BGOBJDEPTH` (`!ERN_42307`) & `DOUTI`/`DOUTU` Encodings:** Without `ERN_42307`, `CR_ISP_BGOBJDEPTH` expects raw IEEE-754 `float32` bits (`fui(depth_clear)`) rather than a scaled integer, and Series 6 `PDS` `DOUTI` / `DOUTU` / TPU border-color tables use pre-`ERN_35421` packet formats.
5. **Linux `7.0` `drm_gem_shmem` Write-Combined (`map_wc`) PAT Coherency:** Linux `7.0`'s `drm_gem_shmem_get_pages()` manages `x86/PAT` `set_pages_array_wc()` transitions automatically when `shmem->map_wc = true`; manual `set_pages_array_wc()` calls cause `x86/PAT` alias conflicts, and skipping `clflush_cache_range()` on `shmem->map_wc` VMAs eliminates `~80 ms`/frame of unnecessary CPU cache-line flushes on Silvermont.
6. **Unified `G6430` BIF MMU + Intel Moorefield `PSB_GTT` Atomic KMS:** Mapping scanout GEM BOs into both `G6430` BIF MMU and `PSB_GTT` (`BGSM = 0x3ff80000`) lets `PIPEB` (`DSPBSURF` `0x7119C`) flip 3D/2D-rendered `1920x1080@60Hz` frames with **zero CPU copy**.

---

## License

All firmware, kernel, Xorg, and tool sources in `open-rogue-fw` are clean-room implementations dual-licensed under **MIT OR GPL-2.0-only** (`SPDX-License-Identifier: GPL-2.0-only OR MIT`), matching upstream Linux `drivers/gpu/drm/imagination/`. `mesa/0001-pvr-g6430-series6-support.patch` is licensed under **MIT**, matching upstream Mesa.
