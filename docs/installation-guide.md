# Installation Guide: Nexus Player → Ubuntu 26.04 LTS Desktop & Server

Follow these **6 linear steps in order** — there is no jumping around. In **Step 3**, simply pick **either** prebuilt binaries (no compiler needed, ~1 minute) **or** compiling from source; every other step is identical.

---

## Prerequisites

- **Hardware:** ASUS/Google Nexus Player (`fugu`), power adapter, and a Micro-USB data cable plugged into your Mac or Linux computer (an HDMI monitor is optional but helpful).
- **Host Tools:** `adb`, `fastboot`, `curl`, `cpio`, `gzip` (and `git`, `python3`, `iasl`, `gcc`/`x86_64-elf-gcc` **only** if you choose to compile from source in Step 3B).
- **TWRP Image:** Download `twrp-3.4.0-0-fugu.img` (used temporarily in RAM for backup and installation — never permanently flashed).

Clone this repository first:
```bash
git clone https://github.com/jay0lee/nexus-player-linux.git
cd nexus-player-linux
```

---

## Step 1: Unlock the Bootloader & Boot TWRP

1. Enter **Fastboot** by holding the **bottom button** on the Nexus Player while plugging in power (~3 seconds) until the Fastboot screen appears.
2. Verify Fastboot sees the device, unlock it *(wipes Android userdata)*, and boot TWRP into RAM:
   ```bash
   fastboot devices
   fastboot oem unlock
   fastboot boot /path/to/twrp-3.4.0-0-fugu.img
   ```
   Wait ~15 seconds until `adb devices` shows your Nexus Player in `recovery`.

---

## Step 2: Back Up Your Device & Extract Broadcom Wi-Fi/BT Firmware

> [!CAUTION]
> **Do not skip this step.** Keep `backups/` safe — it contains your device's unique `factory` partition and stock `boot.img` so you can restore stock Android at any time.

While still booted in TWRP, run:
```bash
mkdir -p backups brcm-firmware

# 1. Back up all critical partitions
for p in boot:mmcblk0p1 recovery:mmcblk0p2 fastboot:mmcblk0p3 factory:mmcblk0p4 \
         splashscreen:mmcblk0p5 panic:mmcblk0p6 misc:mmcblk0p7 temp:mmcblk0p8; do
  name="${p%%:*}"; dev="${p##*:}"
  adb shell "dd if=/dev/block/$dev bs=1048576 2>/dev/null" > "backups/${name}.img"
done
adb shell "dd if=/dev/block/mmcblk0boot0 bs=1048576 2>/dev/null" > backups/mmcblk0boot0.img
adb shell "dd if=/dev/block/mmcblk0boot1 bs=1048576 2>/dev/null" > backups/mmcblk0boot1.img
adb shell "dd if=/dev/block/mmcblk0 bs=1048576 count=1 2>/dev/null" > backups/mmcblk0_gpt_1m.bin

# 2. Extract your device's Broadcom BCM4354 Wi-Fi & Bluetooth firmware from stock /system
adb shell "mount -o ro /dev/block/mmcblk0p10 /system 2>/dev/null || true"
adb pull /system/etc/firmware/brcmfmac4354-sdio.bin brcm-firmware/ 2>/dev/null || true
adb pull /system/etc/firmware/brcmfmac4354-sdio.txt brcm-firmware/ 2>/dev/null || true
adb pull /system/etc/firmware/BCM4354A1.hcd brcm-firmware/BCM.hcd 2>/dev/null || true
ls -lh brcm-firmware/
```
*(Proprietary Broadcom firmware is not redistributed in GitHub Releases, so pulling it from your own device's stock `/system` keeps everything legally clean. If your ROM stores these files under `/system/vendor/firmware/`, pull them from there instead.)*

---

## Step 3: Get the Bootloader, Kernel & Graphics/Audio Packages (`dist/`)

Pick **Option A** (fastest, no compiler needed) **or** **Option B** (compile everything yourself). Both place the required files into `./dist/`.

### Option A: Download Prebuilt Open-Source Binaries *(Recommended — ~1 minute)*

Download the verified 100% open-source, GitHub Actions-built release assets from **[GitHub Releases (`v1.1.0`)](https://github.com/jay0lee/nexus-player-linux/releases/tag/v1.1.0)**:
```bash
mkdir -p dist
BASE="https://github.com/jay0lee/nexus-player-linux/releases/download/v1.1.0"
for f in fugu-uboot-standalone-oss.img initrd-ubuntu-fugu-oss.cpio.gz \
         vmlinuz-6.18.67-fugu linux-image-6.18.67-fugu_6.18.67-2_amd64.deb \
         fugu-graphics-audio_1.2.0_amd64.deb SHA256SUMS.txt; do
  curl -fL "$BASE/$f" -o "dist/$f"
done
(cd dist && grep -E "standalone-oss|initrd-ubuntu|vmlinuz|linux-image|fugu-graphics-audio" SHA256SUMS.txt | sha256sum -c -)
```
*(Optional — verify cryptographic SLSA build provenance directly with GitHub CLI: `gh attestation verify dist/fugu-graphics-audio_1.2.0_amd64.deb --repo jay0lee/nexus-player-linux`, or any other downloaded file in `dist/`.)*

Proceed straight to **Step 4**.

<details>
<summary><strong>Option B: Compile U-Boot & Linux 6.18.67-fugu from Source (~10 minutes)</strong></summary>

1. **Build U-Boot (`v2027.01-rc4` + SFI→ACPI 6.6 patch):**
   ```bash
   mkdir -p build dist && cd build
   git clone --depth 1 --branch v2027.01-rc4 https://source.denx.de/u-boot/u-boot.git
   cd u-boot
   git apply ../../u-boot/patches/0001-fugu-sfi-acpi-bridge.patch
   cp -r ../../u-boot/board/intel/fugu board/intel/
   cp ../../u-boot/arch/x86/dts/fugu.dts arch/x86/dts/
   cp ../../u-boot/configs/fugu_defconfig configs/
   make fugu_defconfig
   make -j$(nproc) NO_PYTHON=1 NO_SDL=1 u-boot.bin   # add CROSS_COMPILE=x86_64-elf- on Apple Silicon macOS
   cd ../..
   ```
2. **Build Linux `6.18.67-fugu` + `.ko` modules:**
   ```bash
   cd build
   curl -LO https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.67.tar.xz
   tar -xf linux-6.18.67.tar.xz && cd linux-6.18.67
   patch -p1 < ../../kernel/patches/0001-fugu-moorefield-linux-6.18.67.patch
   cp ../../kernel/fugu-6.18.67.config .config
   make ARCH=x86_64 olddefconfig
   make -j$(nproc) ARCH=x86_64 KAFLAGS="-Wa,--divide" KCFLAGS="-Wa,--divide" bzImage modules
   cd ../..
   ```
3. **Assemble `./dist/`:**
   ```bash
   ./scripts/build_ubuntu_initrd.sh
   ./scripts/package_kernel_deb.sh
   cp build/linux-6.18.67/arch/x86/boot/bzImage dist/vmlinuz-6.18.67-fugu
   cp initramfs-work/initrd-ubuntu-fugu.cpio.gz dist/initrd-ubuntu-fugu.cpio.gz
   python3 scripts/mkbootimg_fugu.py \
     --kernel dist/vmlinuz-6.18.67-fugu \
     --ramdisk dist/initrd-ubuntu-fugu.cpio.gz \
     --second build/u-boot/u-boot.bin \
     --cmdline "fugu_bootmode=emmc" \
     -o dist/fugu-uboot-standalone.img
   ```
   *(Build the `.deb` from `build/deb-stage/` with `dpkg-deb -Zgzip --build --root-owner-group` and copy it into `dist/linux-image-6.18.67-fugu_6.18.67-2_amd64.deb`. See [open-rogue-fw/README.md](../open-rogue-fw/README.md) to build the graphics/audio stack from source, or grab the prebuilt `fugu-graphics-audio_1.2.0_amd64.deb` / `open_rogue_fw_ldr_blob.h` from `v1.1.0`.)*
</details>

---

## Step 4: Write Ubuntu 26.04 LTS & U-Boot to eMMC

Still in the **same TWRP session** from Step 2:

1. Download the official Ubuntu 26.04 LTS (`resolute`) `amd64` base tarball into the repo root:
   ```bash
   curl -fL https://cdimage.ubuntu.com/ubuntu-base/releases/26.04/release/ubuntu-base-26.04-base-amd64.tar.gz \
     -o ubuntu-base-26.04-base-amd64.tar.gz
   ```
2. Run the automated eMMC prep script (automatically overlays your `brcm-firmware/` into `/boot/initrd.img`, formats `mmcblk0p11`, extracts Ubuntu, flashes `mmcblk0p1`, and reboots):
   ```bash
   ./scripts/prepare_emmc_in_twrp.sh
   ```
*(If `droidboot` pauses once at the Fastboot screen after rebooting from TWRP, run `fastboot continue` to clear its sticky fastboot flag.)*

---

## Step 5: Complete First-Boot Setup Over Micro-USB Serial

After ~15 seconds, the Nexus Player boots into Linux `6.18.67-fugu` and exposes a **Micro-USB serial console** (`/dev/cu.usbmodem*` on macOS, `/dev/ttyACM0` on Linux) and **Micro-USB Ethernet** (`169.254.77.2` / `10.77.0.2`).

1. **Share internet from your host computer over Micro-USB** *(recommended, since `ubuntu-base` does not have `iw` or `wpasupplicant` installed yet)*:
   - **Linux host:** Replace `<usb-iface>` with the new USB Ethernet interface from `ip -br link` (e.g. `enx02f067000001`):
     ```bash
     sudo ip addr add 10.77.0.1/24 dev <usb-iface>
     sudo ip link set <usb-iface> up
     sudo sysctl -w net.ipv4.ip_forward=1
     sudo iptables -t nat -A POSTROUTING -s 10.77.0.0/24 -j MASQUERADE
     ```
   - **macOS host:** Open **System Settings → General → Sharing → Internet Sharing**, share from your active Wi-Fi/Ethernet connection **To computers using: Nexus Player Ubuntu** (or assign `10.77.0.1/24` to that interface and enable NAT). If using macOS Internet Sharing's built-in `192.168.2.x` subnet, run `ip addr add 192.168.2.2/24 dev usb0 && ip route replace default via 192.168.2.1 dev usb0` on the Nexus Player below; for `10.77.0.1`, use `ip route replace default via 10.77.0.1 dev usb0`.
2. **Open the Micro-USB serial console** from your computer:
   ```bash
   screen /dev/cu.usbmodem* 115200   # Linux: screen /dev/ttyACM0 115200
   ```
3. **Add the default route via USB and run `fugu-finish-install`** on the Nexus Player:
   ```bash
   ip route replace default via 10.77.0.1 dev usb0   # or 192.168.2.1 if using macOS Internet Sharing
   fugu-finish-install
   ```
   This installs `systemd`, `openssh-server`, `wpasupplicant`, `bluez`, `alsa-utils`, `linux-image-6.18.67-fugu_6.18.67-2_amd64.deb`, and `fugu-graphics-audio_1.2.0_amd64.deb`, configures the default user (`fugu` / `fugu`), Micro-USB gadget (`fugu-usb-gadget.service`), `512 MiB` ZRAM swap, `schedutil` (`500 MHz – 1.833 GHz`), Wi-Fi tuning, the 1080p HDMI login banner, and the `FUGUTRY1` watchdog clear service, then **reboots hands-free into full Ubuntu 26.04 LTS** with 1080p@60Hz Atomic KMS + HDMI audio active.

---

## Step 6: Connect & Configure Wi-Fi

Once rebooted (~20 seconds), SSH over Micro-USB:
```bash
# macOS (find the "Nexus Player Ubuntu" interface via: networksetup -listallhardwareports)
ssh -B en9 fugu@169.254.77.2   # default password: fugu

# Linux
ssh fugu@10.77.0.2
```

To connect to your WPA2 Wi-Fi network permanently (storing only a one-way PBKDF2 hex PSK, never the plaintext passphrase):
```bash
# 1. Generate the 64-hex-character PSK (copy ONLY the un-commented psk=... line)
wpa_passphrase "YOUR_WIFI_SSID"

# 2. Write /etc/wpa_supplicant/wpa_supplicant-nl80211-wlan0.conf (chmod 600)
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
    psk=<PASTE_64_HEX_PSK_HERE>
}
EOF
sudo chmod 600 /etc/wpa_supplicant/wpa_supplicant-nl80211-wlan0.conf
sudo systemctl enable --now wpa_supplicant-nl80211@wlan0.service
```
Change your default password (`passwd`), and you're done — you now have a standalone Ubuntu 26.04 LTS `x86_64` system with 1080p@60Hz HDMI output and ALSA HDMI audio!

### Optional: Launch a Wayland or X11 Desktop & Test HDMI Audio

If `fugu-graphics-audio` was installed in Step 3A, the PowerVR `G6430` KMS/2D driver (`fugu_rgx_drm`) and HDMI audio (`FuguHDMI`) are already active. Install your preferred desktop packages and launch with `fugu-gui`:

```bash
# Test HDMI audio over your TV/monitor speakers
speaker-test -D default -c 2 -t wav -l 1

# Native Wayland desktop (recommended)
sudo apt install -y --no-install-recommends labwc foot xwayland x11-apps fonts-dejavu-core
sudo fugu-gui wayland       # or: sudo fugu-gui wayland-demo

# Hardware-accelerated X11 desktop
sudo apt install -y --no-install-recommends xserver-xorg-core xinit openbox xterm x11-apps
sudo fugu-gui start         # or: sudo fugu-gui demo
```

### Upgrading an Existing `v1.0.0` Installation

If you already installed `v1.0.0`, upgrade in place directly on the Nexus Player with zero reflashing:
```bash
BASE="https://github.com/jay0lee/nexus-player-linux/releases/download/v1.1.0"
curl -fLO "$BASE/linux-image-6.18.67-fugu_6.18.67-2_amd64.deb"
curl -fLO "$BASE/fugu-graphics-audio_1.2.0_amd64.deb"
sudo dpkg -i linux-image-6.18.67-fugu_6.18.67-2_amd64.deb fugu-graphics-audio_1.2.0_amd64.deb
sudo usermod -aG audio,video,render "$USER"
sudo reboot
```

---

## Restoring Stock Android

Because `boot0`, `boot1`, `fastboot`, `recovery`, and `factory` are never modified, you can revert to stock Android at any time by booting TWRP and restoring your `backups/boot.img`:
```bash
fastboot boot /path/to/twrp-3.4.0-0-fugu.img
adb push backups/boot.img /tmp/boot.img
adb shell "dd if=/tmp/boot.img of=/dev/block/mmcblk0p1 bs=4096 conv=fsync"
```
