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

## 4. Comparison to Raspberry Pi Models

In practice, the Nexus Player sits **between a Raspberry Pi 3B+ and a Raspberry Pi 4B (1 GB)** — roughly ~1.5–2× faster than a Pi 3B+ and ~70% of a Pi 4B in raw CPU compute, while **outperforming a Pi 4B by ~4–6× on encrypted workloads** thanks to hardware `AES-NI`, running much cooler under passive cooling (`56°C` max vs. `80°C` throttling on a bare Pi 4), offering faster built-in eMMC (`82 MB/s`) than typical microSD cards, and running native `x86_64` (`amd64`) binaries and `/dev/kvm`.
