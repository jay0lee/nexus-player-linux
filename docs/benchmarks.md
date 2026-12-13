# Hardware Validation, Benchmarks & Raspberry Pi Comparison

All measurements below were captured live on an ASUS/Google Nexus Player (`fugu`, Intel Atom Z3560, `1 GiB` RAM, `8 GiB` eMMC) running standalone **Ubuntu 26.04 LTS (`amd64`)** on **Linux `7.0-fugu`** (and initial bring-up `6.18.67-fugu`) booted via our **U-Boot SFI → ACPI 6.6 bridge**.

---

## 1. Formal ACPI Compliance (`iasl` & `fwts`)

```text
# iasl -d DSDT && iasl -va DSDT.dsl
Compilation successful. 0 Errors, 0 Warnings, 0 Remarks, 4 Optimizations

# fwts acpitables checksum fadt madt mcfg spcr xsdt method
Test           |Pass |Fail |Abort|Warn |Skip |Info |
---------------+-----+-----+-----+-----+-----+-----+
acpitables     |    9|     |     |     |     |     |
checksum       |   10|     |     |     |     |     |
fadt           |   12|     |     |     |    2|    1|
madt           |   26|     |     |     |     |     |
mcfg           |    2|     |     |     |     |     |
method         |   74|     |     |     |  214|     |
spcr           |    1|     |     |     |     |     |
xsdt           |    1|     |     |     |     |     |
---------------+-----+-----+-----+-----+-----+-----+
Total:         |  135|    0|    0|    0|  216|    1|
---------------+-----+-----+-----+-----+-----+-----+
```

---

## 2. CPU Frequency Scaling (`500 MHz – 1.833 GHz`) & Thermal Curve

Monitored via `intel_cpufreq` (`schedutil` governor), live `MSR 0x198`, and `coretemp` (`TjMax = 90°C`):

| Workload State | Active Ratio / VID (`MSR 0x198`) | Frequency (`cpu0..3`) | Die Temps (`Core 0..3`) | Result |
| :--- | :--- | :--- | :--- | :--- |
| **Quiet Idle** | `0x0631` (ratio `6`, VID `0x31`) | **`500.0 MHz`** | **`37.0°C – 38.0°C`** | `9°C` cooler than fixed `1.00 GHz` |
| **Light Interactive** | `0x0b37` / `0x0e3d` / `0x0f3f` | `917 MHz – 1.25 GHz` | `40.0°C – 42.0°C` | Smooth per-core scaling |
| **4-Core + VM Stress** (`stress-ng --cpu 4 --vm 2 --vm-bytes 192M`) | **`0x164d`** across all 4 cores | **`1,833.3 MHz`** (all 4 cores) | **`53.0°C – 56.0°C` peak** | `930.66` CPU bogo-ops/s, `23,847.62` VM bogo-ops/s, `34°C` below `TjMax`, `0` errors |
| **+2s Cooldown** | Stepping back down to `0x0631` | `1.83 → 0.96 → 0.50 GHz` | **`40.0°C – 43.0°C`** | `ERR: 0, MIS: 0` in `/proc/interrupts` |

---

## 3. Subsystem Benchmarks

| Benchmark | Command / Method | Measured Result |
| :--- | :--- | :--- |
| **Hardware AES-NI Crypto** | `openssl speed -evp aes-128-gcm` (16 KiB blocks, 1 core) | **`275.06 MB/s` (`2.20 Gbit/s`)** |
| **eMMC Sequential Read** | `hdparm -tT /dev/mmcblk0` | **`82.22 MB/s`** buffered / **`928.88 MB/s`** cached |
| **Micro-USB Ethernet (`usb0`)** | Sustained `scp` transfer over USB 2.0 `CDC NCM` | **`39.6 MB/s` (`317 Mbit/s`)** |
| **TCP Stack Loopback** | `iperf3 -c 127.0.0.1` | **`8.76 Gbit/s`** (`0` retransmits) |
| **Idle Memory Footprint** | `free -h` + `swapon --show` | **`87 MiB` used** / `855 MiB` available + `512 MiB` `/dev/zram0` |
| **Loadable Modules (`=m`)** | `modprobe` (`kvm_intel`, `wireguard`, `nf_tables`, `nft_nat`, `nft_masq`, `tun`, `veth`, `bridge`, `bnep`, `exfat`, `fuse`, `overlay`, `usb_storage`, `ftdi_sio`, `cp210x`) | **`15 / 15` PASS** (`/dev/kvm`, `/dev/net/tun`, `/dev/fuse` verified) |
| **CPU Microcode** | `CPUID 0x506A0` (`06-5a-00`) | Revision `0x00000034` (Intel never published OS-loadable microcode for `06-5a-00`) |

---

## 4. PowerVR G6430 2D & 3D/Compute GPU Benchmarks (`Linux 7.0.14-48-fugu`)

Measured live on the Nexus Player's 4-cluster **PowerVR Series 6 G6430 (`BVNC 1.72.4.12`)** running `open-rogue-fw` + `fugu_rgx_drm.ko` (`v1.2.0`) + patched Mesa `powervr` **Vulkan `1.2.370`** + **Zink OpenGL `3.2` / OpenGL ES `3.1`**, compared directly against 4-core Atom Z3560 CPU software rendering (`llvmpipe`, LLVM 22.1.2) and across `200 MHz` vs `533 MHz` GPU clocks:

![Live 1920x1080 Wayland 3D desktop on PowerVR G6430 running labwc (gles2), vulkaninfo in foot, vkcube, and es2gears_wayland](images/fugu-wayland-3d.png)

### 3D OpenGL ES `3.1` (`Zink` over `Vulkan 1.2`) — `glmark2-es2-wayland` (`800x600 --off-screen`) & `es2gears_wayland`

| Benchmark / Scene | PowerVR `G6430` @ `533 MHz` | PowerVR `G6430` @ `200 MHz` | Atom Z3560 CPU (`llvmpipe`) | `533 MHz` GPU vs CPU Speedup |
| :--- | :---: | :---: | :---: | :---: |
| **`glmark2` Overall Score** | **`72`** (`~25%` CPU) | **`69`** (`~19%` CPU) | `33` (`41–87%` CPU) | **`2.18×` higher score** |
| `[bump] bump-render=high-poly` | **`39 FPS`** (`21%` CPU) | `25 FPS` (`11%` CPU) | `10 FPS` (`41%` CPU) | **`3.90×` faster** (`1.56×` vs `200 MHz`) |
| `[shading] shading=phong` | **`55 FPS`** (`23%` CPU) | `39 FPS` (`13%` CPU) | `17 FPS` (`54%` CPU) | **`3.24×` faster** (`1.41×` vs `200 MHz`) |
| `[effect2d] kernel=3x3` | **`59 FPS`** (`23%` CPU) | `36 FPS` (`19%` CPU) | `20 FPS` (`84%` CPU) | **`2.95×` faster** (`3.7×` lower CPU) |
| `[conditionals] fragment-steps=5` | **`90 FPS`** (`27%` CPU) | `82 FPS` (`23%` CPU) | `33 FPS` (`65%` CPU) | **`2.73×` faster** |
| `[shading] shading=gouraud` | **`69 FPS`** (`25%` CPU) | `63 FPS` (`16%` CPU) | `26 FPS` (`46%` CPU) | **`2.65×` faster** |
| `[loop] fragment-steps=5` | **`90 FPS`** (`27%` CPU) | `83 FPS` (`23%` CPU) | `35 FPS` (`64%` CPU) | **`2.57×` faster** |
| `[build] use-vbo=true` | **`85 FPS`** (`27%` CPU) | `89 FPS` (`20%` CPU) | `44 FPS` (`49%` CPU) | **`1.93×` faster** |
| `[texture] default` | **`103–150 FPS`** (`26%` CPU) | **`150 FPS`** (`26%` CPU) | `93 FPS` (`87%` CPU) | **`1.61×` faster** (`3.3×` lower CPU) |
| **`es2gears_wayland` (live 1080p HDMI `labwc`)** | **`59.94 FPS`** (`60 Hz` VSync ceiling) | **`59.46 FPS`** | `54.60 FPS` | Locked `60 Hz` + GPU-composited desktop |
| **50-Process Vulkan/Zink Teardown Stress** | **`50 / 50 PASS`** | — | — | **`0 KB` `SUnreclaim` leak, `0` BIF faults** |

### 2D `TLA` & Atomic KMS (`1920x1080` `XRGB8888`, `fugu_2d_bench` & `fugu_kms_test`)

| Workload (`1920x1080` 32bpp, `8.29 MB`/frame) | PowerVR `G6430` @ `533 MHz` | PowerVR `G6430` @ `200 MHz` | Atom Z3560 CPU | Result / Speedup |
| :--- | :---: | :---: | :---: | :--- |
| **Live `1080p` Backbuffer → HDMI Flip** | **`362.8 FPS` (`6.02 GB/s`)** | `309.3 FPS` (`5.13 GB/s`) | `9.0–14.9 FPS` (`/dev/fb0`) | **`24.3× – 40.3×` faster** |
| **Offscreen `1080p` GEM BO → BO Blit** | **`358.8 FPS` (`5.95 GB/s`)** | `308.0 FPS` (`5.11 GB/s`) | `159–212 FPS` (`memcpy`) | **`1.69× – 2.25×` faster** + `~0%` CPU |
| **`1080p` Solid Fill (`1` op/kick)** | **`384.3 FPS` (`3.19 GB/s`)** | `330.5 FPS` (`2.74 GB/s`) | `549.5 FPS` (`memset`) | Offloaded to GPU (`1.16×` clock scaling) |
| **Batched `64x64` UI Fills (`2,000` ops/ioctl)** | **`127,673 rects/s` (`0.52 GPix/s`)** | `120,096 rects/s` (`0.49 GPix/s`) | — | Auto-split across `TLA` kicks |
| **Atomic KMS Zero-Copy `PSB_GTT` Page-Flip** | **`60.05 FPS` (`16.65 ms/flip`)** | **`60.05 FPS`** | — | Tear-free `60 Hz` PCI-MSI VBlank IRQs |
| **`1080p` Fill + `ROP4` + 4-Way Overlap Check** | **`0 / 2,073,600` mismatches** | **`0 / 2,073,600` mismatches** | Golden reference | **100% pixel-exact** |

---

## 5. Comparison to Raspberry Pi Models

In practice, the Nexus Player sits **between a Raspberry Pi 3B+ and a Raspberry Pi 4B (1 GB)** — roughly ~1.5–2× faster than a Pi 3B+ and ~70% of a Pi 4B in raw CPU compute, while **outperforming a Pi 4B by ~4–6× on encrypted workloads** thanks to hardware `AES-NI`, running much cooler under passive cooling (`56°C` max vs. `80°C` throttling on a bare Pi 4), offering faster built-in eMMC (`82 MB/s`) than typical microSD cards, and running native `x86_64` (`amd64`) binaries and `/dev/kvm`.
