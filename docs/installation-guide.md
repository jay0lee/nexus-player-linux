# Installation Guide: Turning a Nexus Player into an Ubuntu 26.04 LTS Server

This guide walks through converting an **ASUS/Google Nexus Player (`fugu`)** into a standalone, cold-booting **Ubuntu 26.04 LTS (`amd64`)** headless Linux server with full eMMC backups so you can restore stock Android at any time.

---

## Prerequisites

- **Hardware:**
  - ASUS/Google Nexus Player (`fugu`) + power adapter
  - Micro-USB data cable connected to a Linux or macOS host
  - *(Recommended during initial setup)* HDMI monitor (for viewing `droidboot`/installer progress)
- **Host Tools:**
  - `adb` and `fastboot` (`android-platform-tools`)
  - `git`, `python3`, `curl`, `acpica-tools` (`iasl`), `e2fsprogs` (`mke2fs`), `cpio`, `gzip`
  - **x86_64 GCC toolchain:** native `gcc` on an `x86_64` Linux host, or `x86_64-elf-gcc` (Homebrew on Apple Silicon macOS)
  - A Nexus Player **TWRP** recovery image (e.g., `twrp-3.4.0-0-fugu.img`) for safe RAM-only eMMC backup and firmware extraction

---

## Choose Your Installation Path

You can either **grab the prebuilt 100% open-source binaries** (no compiler needed) or **compile U-Boot and Linux from source**:

- **Option A — Quick Install (Prebuilt Binaries from [GitHub Releases](https://github.com/jay0lee/nexus-player-linux/releases/latest)):**
  - Complete **Step 1** (Unlock) and **Step 2** (Backup & extract your device's Broadcom `BCM4354` firmware).
  - Skip Steps 3 & 4! Download `fugu-uboot-standalone-oss.img`, `fugu-uboot-ram-rescue-oss.img`, `initrd-ubuntu-fugu-oss.cpio.gz`, and `linux-image-6.18.67-fugu_6.18.67-1_amd64.deb` from the latest GitHub Release and verify `SHA256SUMS.txt`.
  - *(Optional, for Wi-Fi & Bluetooth)* Append your own extracted Broadcom `BCM4354` firmware to the blob-free initrd in one command (no recompiling needed):
    ```bash
    ./scripts/append_brcm_firmware.sh initrd-ubuntu-fugu-oss.cpio.gz \
      initramfs-work/rootfs/lib/firmware/brcm \
      initramfs-work/initrd-ubuntu-fugu.cpio.gz
    ```
  - Jump straight to **Step 6** (Install Ubuntu 26.04 LTS onto eMMC).
- **Option B — Compile Everything from Source:** Follow every step below (`Steps 1–7`) in order.

---

## Step 1: Unlock the Bootloader

1. Connect the Nexus Player to your computer via Micro-USB.
2. Enter **Fastboot** by holding the **bottom button** while plugging in power (~3 seconds) until the Fastboot screen appears (or run `adb reboot bootloader` from Android).
3. Verify visibility and unlock (note: unlocking wipes Android userdata):
   ```bash
   fastboot devices
   fastboot oem unlock
   ```

---

## Step 2: Full 15-Partition eMMC Backup & Broadcom Firmware Extraction

> [!CAUTION]
> **Do not skip this step.** Backing up every partition preserves your device's unique `factory` partition, stock `boot.img`, and recovery path.

1. Boot TWRP into RAM (never flashes recovery):
   ```bash
   fastboot boot twrp-3.4.0-0-fugu.img
   ```
2. Back up all partitions over `adb` to `./device-dump/backups/`:
   ```bash
   mkdir -p device-dump/backups
   for p in boot:mmcblk0p1 recovery:mmcblk0p2 fastboot:mmcblk0p3 factory:mmcblk0p4 \
            splashscreen:mmcblk0p5 panic:mmcblk0p6 misc:mmcblk0p7 temp:mmcblk0p8; do
     name="${p%%:*}"; dev="${p##*:}"
     adb shell "dd if=/dev/block/$dev bs=1048576 2>/dev/null" > "device-dump/backups/${name}.img"
   done
   adb shell "dd if=/dev/block/mmcblk0boot0 bs=1048576 2>/dev/null" > device-dump/backups/mmcblk0boot0.img
   adb shell "dd if=/dev/block/mmcblk0boot1 bs=1048576 2>/dev/null" > device-dump/backups/mmcblk0boot1.img
   adb shell "dd if=/dev/block/mmcblk0 bs=1048576 count=1 2>/dev/null" > device-dump/backups/mmcblk0_gpt_1m.bin
   ```
3. Extract your device's proprietary **Broadcom `BCM4354` Wi-Fi & Bluetooth firmware** from stock Android `/system` (mount `/system` read-only in TWRP):
   ```bash
   mkdir -p initramfs-work/rootfs/lib/firmware/brcm
   adb shell "mount -o ro /dev/block/mmcblk0p10 /system 2>/dev/null || true"
   adb pull /system/etc/firmware/brcmfmac4354-sdio.bin initramfs-work/rootfs/lib/firmware/brcm/
   adb pull /system/etc/firmware/brcmfmac4354-sdio.txt initramfs-work/rootfs/lib/firmware/brcm/
   adb pull /system/etc/firmware/BCM4354A1.hcd initramfs-work/rootfs/lib/firmware/brcm/BCM.hcd
   ```
   *(If your stock ROM uses slightly different Broadcom filenames under `/system/vendor/firmware` or `/system/etc/firmware`, copy the `4354` Wi-Fi `.bin` + NVRAM `.txt` as `brcmfmac4354-sdio.{bin,txt}` and the `.hcd` Bluetooth patch as `BCM.hcd`. Also download `regulatory.db` and `regulatory.db.p7s` from `wireless-regdb` into `initramfs-work/rootfs/lib/firmware/`.)*

---

## Step 3: Build U-Boot (`SFI → ACPI 6.6`)

```bash
mkdir -p build && cd build
git clone --depth 1 --branch v2027.01-rc4 https://source.denx.de/u-boot/u-boot.git
cd u-boot

# Apply the upstream patch and copy Nexus Player board files
git apply ../../u-boot/patches/0001-fugu-sfi-acpi-bridge.patch
cp -r ../../u-boot/board/intel/fugu board/intel/
cp ../../u-boot/arch/x86/dts/fugu.dts arch/x86/dts/
cp ../../u-boot/configs/fugu_defconfig configs/

# Configure & build (omit CROSS_COMPILE on native x86_64 Linux)
make fugu_defconfig
make -j$(nproc) CROSS_COMPILE=x86_64-elf- NO_PYTHON=1 NO_SDL=1 u-boot.bin
```

---

## Step 4: Build Mainline Linux `6.18.67-fugu` & Modules

```bash
cd build
curl -LO https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.67.tar.xz
tar -xf linux-6.18.67.tar.xz
cd linux-6.18.67

# Apply Moorefield/fugu patch & verified kernel config
patch -p1 < ../../kernel/patches/0001-fugu-moorefield-linux-6.18.67.patch
cp ../../kernel/fugu-6.18.67.config .config
make ARCH=x86_64 olddefconfig

# Compile bzImage and loadable .ko modules (omit CROSS_COMPILE on native x86_64 Linux)
make -j$(nproc) ARCH=x86_64 CROSS_COMPILE=x86_64-elf- KAFLAGS="-Wa,--divide" KCFLAGS="-Wa,--divide" bzImage modules
```

Package the kernel and `.ko` modules for Debian/Ubuntu (`dpkg -i`):
```bash
./scripts/package_kernel_deb.sh
```

---

## Step 5: Build the Initramfs & Boot Images

1. Download the official **Ubuntu 26.04 LTS (`resolute`) `amd64` base tarball** into `ubuntu-rootfs/ubuntu-base-26.04-base-amd64.tar.gz` (from `cdimage.ubuntu.com/ubuntu-base/`).
2. Build the minimal Ubuntu initramfs (`e2fsck` + `brcm/` firmware + `regulatory.db`):
   ```bash
   ./scripts/build_ubuntu_initrd.sh
   ```
3. Build the standalone cold-boot image (`fugu-uboot-standalone.img`) and RAM-rescue image (`fugu-uboot-ram-rescue.img`):
   ```bash
   # Standalone eMMC boot image (boots /boot/vmlinuz on mmcblk0p11, with RAM fallback)
   python3 scripts/mkbootimg_fugu.py \
     --kernel build/linux-6.18.67/arch/x86/boot/bzImage \
     --ramdisk initramfs-work/initrd-ubuntu-fugu.cpio.gz \
     --second build/u-boot/u-boot.bin \
     --cmdline "fugu_bootmode=emmc" \
     -o fugu-uboot-standalone.img

   # RAM-rescue image (always boots the embedded kernel from RAM)
   python3 scripts/mkbootimg_fugu.py \
     --kernel build/linux-6.18.67/arch/x86/boot/bzImage \
     --ramdisk initramfs-work/initrd-ubuntu-fugu.cpio.gz \
     --second build/u-boot/u-boot.bin \
     -o fugu-uboot-ram-rescue.img
   ```

---

## Step 6: Install Ubuntu 26.04 LTS onto eMMC (`mmcblk0p11`)

1. Stage the installer payload (set `WIFI_SSID` if using an open setup network, or pre-stage packages over Micro-USB):
   ```bash
   WIFI_SSID="YOUR_SETUP_WIFI" ./scripts/build_installer_images.sh
   ```
2. Flash the temporary staging image to `cache` (`mmcblk0p9`) via TWRP `adb push` + `dd` (or `fastboot`) and boot the automated RAM installer:
   ```bash
   fastboot boot fugu-ubuntu-installer-boot.img
   ```
   The installer formats `/dev/mmcblk0p11` (`5.8 GiB` ext4), extracts Ubuntu 26.04 LTS, installs `systemd`, `openssh-server`, `wpasupplicant`, `bluez`, `iw`, `sudo`, configures the default user (`fugu` / `fugu`), ZRAM swap (`512 MiB`), Micro-USB composite gadget (`usb0` + `ttyGS0`), and `/boot/{vmlinuz,initrd.img}`.
3. Once booted into Ubuntu, connect over Micro-USB SSH:
   ```bash
   # macOS (find the "Nexus Player Ubuntu" interface via networksetup -listallhardwareports, e.g. en9)
   ssh -B en9 fugu@169.254.77.2

   # Linux host (assign 169.254.77.1/16 or 10.77.0.1/24 to the usb0/enx* interface)
   ssh fugu@10.77.0.2
   ```
4. Install your `.deb` kernel/modules package and flash `fugu-uboot-standalone.img` to `mmcblk0p1` (`boot`):
   ```bash
   sudo dpkg -i /tmp/linux-image-6.18.67-fugu_6.18.67-1_amd64.deb
   sudo dd if=/tmp/fugu-uboot-standalone.img of=/dev/mmcblk0p1 bs=4096 conv=fsync
   sync
   ```
   *(If you entered via the physical fastboot button, run `fastboot continue` once if `droidboot` pauses at fastboot on the first reboot; thereafter `sudo reboot` is 100% hands-free.)*

---

## Step 7: Configure WPA2 Wi-Fi (Zero Plaintext Passphrase on Disk)

Use `wpa_passphrase` to store only the one-way PBKDF2 256-bit hex key in `/etc/wpa_supplicant/wpa_supplicant-nl80211-wlan0.conf` (`chmod 600`):

```bash
sudo tee /etc/wpa_supplicant/wpa_supplicant-nl80211-wlan0.conf > /dev/null << 'EOF'
ctrl_interface=DIR=/run/wpa_supplicant GROUP=netdev
update_config=0
country=US

network={
    ssid="YOUR_WIFI_SSID"
    scan_ssid=1
    proto=RSN
    key_mgmt=WPA-PSK
    pairwise=CCMP
    group=CCMP
    ieee80211w=0
    psk=<64-HEX-OUTPUT-FROM-wpa_passphrase>
}
EOF
sudo chmod 600 /etc/wpa_supplicant/wpa_supplicant-nl80211-wlan0.conf
sudo systemctl enable --now wpa_supplicant-nl80211@wlan0.service
```

*(Note: `BCM4354` firmware `7.35.349` uses WPA2-PSK; setting `key_mgmt=WPA-PSK` and `ieee80211w=0` ensures reliable association on WPA2/WPA3 transition-mode access points.)*

---

## Restoring Stock Android

Because `boot0`, `boot1`, `fastboot`, `recovery`, and `factory` were never modified, returning to stock Android only requires booting TWRP and restoring `boot.img` (`mmcblk0p1`) and formatting `userdata` (`mmcblk0p11`):
```bash
fastboot boot twrp-3.4.0-0-fugu.img
adb push device-dump/backups/boot.img /tmp/boot.img
adb shell "dd if=/tmp/boot.img of=/dev/block/mmcblk0p1 bs=4096 conv=fsync"
```
