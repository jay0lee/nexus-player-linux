# Boot Architecture & Self-Healing Watchdog (`fugu`)

## 1. Boot Chain Overview

The ASUS/Google Nexus Player (`fugu`) boots via Intel's signed **IFWI** (`mmcblk0boot0`) into Google's **droidboot** bootloader (`mmcblk0p3`). Because IFWI enforces Intel OEM Secure Boot on `boot0` (but allows unsigned `boot.img` payloads once `fastboot oem unlock` is set), we **never modify `boot0`, `boot1`, or `fastboot`**. Instead, we pack **U-Boot** into the `second` stage slot of a standard AOSP `boot.img` flashed to `mmcblk0p1` (`boot`):

```mermaid
flowchart TD
    A["Intel IFWI (mmcblk0boot0, untouched)"] --> B["droidboot (mmcblk0p3, unlocked)"]
    B -->|"Loads AOSP boot.img from mmcblk0p1 (or fastboot boot RAM)"| C["U-Boot @ 0x10f00000 (second stage)"]
    C --> D["Parses Intel SFI tables & generates ACPI 6.6 tables (RSDP @ ~0x3a548000)"]
    D --> E{"Check boot_emmc_first & FUGUTRY1 DRAM bootguard"}
    E -->|"Normal cold boot (eMMC primary)"| F["ext4load mmc 0:b /boot/vmlinuz & /boot/initrd.img"]
    E -->|"RAM rescue OR FUGUTRY1 fallback"| G["zboot embedded known-good bzImage + initrd from boot.img"]
    F --> H["Linux 7.0-fugu (zboot 64-bit)"]
    G --> H
    H --> I["Ubuntu initramfs-tools: fsck /dev/mmcblk0p11 + run-init"]
    I --> J["Ubuntu 26.04 LTS (systemd) on /dev/mmcblk0p11"]
    J --> K["fugu-bootguard-clear.service clears 0x0fffff00"]
```

### Why `droidboot` Needs a Real Kernel + Ramdisk in `boot.img`
When `droidboot` validates `mmcblk0p1` (`boot`) on cold boot, it verifies that the AOSP header contains non-zero `kernel_size` and `ramdisk_size` fields (and `fastboot boot` enforces a ~14.1 MiB total image limit). Packing a verified fallback `bzImage` (`~10.6 MiB`) + `initrd-ubuntu-fugu.cpio.gz` (`~2.0 MiB`) + `u-boot.bin` (`~543 KiB`) totals **`~13.7 MiB`**, satisfying `droidboot` while simultaneously giving U-Boot an embedded fallback kernel in RAM (`0x10008000`).

### Controlling RAM-First vs. eMMC-First Boot
`board/intel/fugu/fugu.c` inspects the AOSP header `cmdline` at `0x10007800`:
- **Standalone image (`--cmdline "fugu_bootmode=emmc"`):** Sets `boot_emmc_first=1`, instructing `bootcmd` to load `/boot/vmlinuz` and `/boot/initrd.img` from Ubuntu's ext4 root partition (`mmc 0:b` = `mmcblk0p11`), falling back to the embedded RAM kernel if `ext4load` fails.
- **RAM-rescue image (no `fugu_bootmode=emmc`):** Leaves `boot_emmc_first` unset, so `fastboot boot fugu-uboot-ram-rescue.img` boots the RAM-bundled kernel directly into `/dev/mmcblk0p11`, bypassing `/boot/vmlinuz` on eMMC.

---

## 2. Self-Healing Persistent-DRAM Watchdog Guard (`FUGUTRY1`)

Intel's IFWI arms a **90-second SCU hardware watchdog** before handing off to `droidboot`. Normally, Linux's `intel-mid_wdt` driver disarms it at ~6 seconds into boot. If a broken `/boot/vmlinuz` hangs before `intel-mid_wdt` probes, the SCU hardware watchdog resets the SoC after 90 seconds.

To prevent a bad `/boot/vmlinuz` update from ever stranding the device:
1. `fugu.env` reserves 1 page of physical RAM (`memmap=4K%0x0ffff000-1+2`) immediately above the `ramoops` buffer (`0x0fde7000`, size `0x218000`). DRAM contents survive warm PCI (`0xCF9`) and SCU watchdog resets.
2. Before setting `boot_emmc_first=1`, [fugu.c](../u-boot/board/intel/fugu/fugu.c) checks `0x0fffff00`:
   - If `*guard != "FUGUTRY1"`, it writes `"FUGUTRY1"` (`clflush` to DRAM) and boots `/boot/vmlinuz` from eMMC.
   - If `*guard == "FUGUTRY1"` (meaning the previous boot failed before Ubuntu reached `multi-user.target`), U-Boot clears `*guard`, prints `BOOTGUARD: Previous eMMC boot failed; booting safe fallback kernel!`, and boots the known-good kernel embedded in `mmcblk0p1`.
3. On every healthy boot, `fugu-bootguard-clear.service` runs after `multi-user.target`:
   ```bash
   dd if=/dev/zero of=/dev/mem bs=8 count=1 seek=33554400 conv=notrunc
   ```
   clearing `0x0fffff00` so subsequent normal reboots continue booting `/boot/vmlinuz` from eMMC.

---

## 3. eMMC Partition Layout & Safety Rules

| Partition | Name | Size | Role in Linux Setup | Safe to Modify? |
| :--- | :--- | ---: | :--- | :---: |
| `mmcblk0boot0` / `boot1` | IFWI | 4 MiB each | Intel signed firmware & BootROM stage | **NEVER** |
| `mmcblk0p1` | `boot` | 16 MiB | `fugu-uboot-standalone.img` (U-Boot + fallback kernel) | Yes (keep backup!) |
| `mmcblk0p2` | `recovery` | 16 MiB | Stock Android Recovery | Keep stock |
| `mmcblk0p3` | `fastboot` | 16 MiB | Stock `droidboot` bootloader | **NEVER** |
| `mmcblk0p4` | `factory` | 6 MiB | Calibration / MAC / Wi-Fi NVRAM | **NEVER** |
| `mmcblk0p5`..`p8` | `splashscreen`, `panic`, `misc`, `temp` | 1–16 MiB | Bootloader state / splash | Leave untouched |
| `mmcblk0p9` | `cache` | 256 MiB | Unused stock Android `/cache` (optional extra ext4 space) | Optional |
| `mmcblk0p10` | `system` | 1.0 GiB | Unused stock Android `/system` (optional extra ext4 space) | Optional |
| `mmcblk0p11` | `userdata` | **5.8 GiB** | **Ubuntu 26.04 LTS ext4 rootfs (`/`)** | Yes |

### Flashing `mmcblk0p1` Without Modern `fastboot` Protocol Hangs
Modern Android `fastboot` (`platform-tools` v34+) sends a dynamic-partition `Fetching super` probe during `fastboot flash boot` that 2015 `droidboot` does not understand, causing `fastboot flash` to hang. The reliable method is:
1. Write `fugu-uboot-standalone.img` directly from Linux (or TWRP) via `dd if=fugu-uboot-standalone.img of=/dev/mmcblk0p1 bs=4096 conv=fsync` and verify the SHA-256 readback.
2. If you entered fastboot via the physical button, run `fastboot continue` once to clear `droidboot`'s sticky fastboot SRAM flag. Subsequent `sudo reboot` commands (with `/sys/kernel/reboot/type = pci`) reboot cleanly straight back into Ubuntu.
