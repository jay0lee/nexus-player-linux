# Installation Guide: Nexus Player → Ubuntu 26.04 LTS Desktop & Server

Follow these **linear steps in order** — there is no jumping around. In **Step 3**, simply pick **either** prebuilt binaries (no compiler needed, ~30 seconds) **or** compiling from source; after **Step 6**, you have a clean base Ubuntu 26.04 LTS system and can optionally pick a lightweight desktop in **Step 7** (`Labwc`, `Lubuntu/LXQt`, or `Xubuntu/XFCE`).

---

## Prerequisites

- **Hardware:** ASUS/Google Nexus Player (`fugu`), power adapter, and a Micro-USB data cable plugged into your Mac or Linux computer (an HDMI monitor is optional but helpful).
- **Host Tools:** `adb`, `fastboot`, `curl`, `cpio`, `gzip` (and `git`, `python3`, `iasl`, `gcc` **only** if you choose to compile from source in Step 3B).

Clone this repository and download the official **[TWRP `3.4.0-0` for Nexus Player (`fugu`)](https://dl.twrp.me/fugu/twrp-3.4.0-0-fugu.img.html)** image (used temporarily in RAM for backup and installation — never permanently flashed):
```bash
git clone https://github.com/jay0lee/nexus-player-linux.git
cd nexus-player-linux

curl -fL -e "https://dl.twrp.me/fugu/twrp-3.4.0-0-fugu.img.html" \
  https://dl.twrp.me/fugu/twrp-3.4.0-0-fugu.img -o twrp-3.4.0-0-fugu.img
echo "260d3074c3e7cafa2f4a55535b4de4712e63f65246e5e2fd89529d5d2363ccff  twrp-3.4.0-0-fugu.img" | shasum -a 256 -c -
```

---

## Step 1: Unlock the Bootloader & Boot TWRP

1. Enter **Fastboot** by holding the **bottom button** on the Nexus Player while plugging in power (~3 seconds) until the Fastboot screen appears.
2. Verify Fastboot sees the device, unlock it *(wipes Android userdata)*, and boot TWRP into RAM:
   ```bash
   fastboot devices
   fastboot oem unlock
   fastboot boot twrp-3.4.0-0-fugu.img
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

# 2. Extract your device's Broadcom Wi-Fi calibration, MAC address & Bluetooth patch,
#    plus fetch the mainline Linux BCM4354 firmware from kernel.org:
adb shell "mkdir -p /mnt/sys /mnt/fac && mount -o ro /dev/block/mmcblk0p10 /mnt/sys 2>/dev/null || true; mount -o ro /dev/block/mmcblk0p4 /mnt/fac 2>/dev/null || true"
adb pull /mnt/sys/etc/wifi/bcmdhd.cal brcm-firmware/bcmdhd.cal
adb pull /mnt/sys/vendor/firmware/BCM4350C0.hcd brcm-firmware/BCM4350C0.hcd
adb pull /mnt/fac/wifi/mac.txt brcm-firmware/mac.txt 2>/dev/null || true
curl -fL "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/cypress/cyfmac4354-sdio.bin" \
  -o brcm-firmware/brcmfmac4354-sdio.bin
curl -fL "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/cypress/cyfmac4354-sdio.clm_blob" \
  -o brcm-firmware/brcmfmac4354-sdio.clm_blob
ls -lh brcm-firmware/
```
*(Proprietary Broadcom firmware is not redistributed in GitHub Releases; `prepare_emmc_in_twrp.sh` automatically normalizes `bcmdhd.cal`, `mac.txt`, and `BCM4350C0.hcd` into the filenames expected by mainline `brcmfmac` and `btbcm`.)*

---

## Step 3: Get the One-Time Bootstrap Images (`dist/`)

You only need the U-Boot + initrd + initial kernel bootstrap files once during installation — afterward, all kernel, GPU, Xorg, and audio updates (`fugu-support`, `linux-image-fugu`, `xserver-xorg-video-fugu`) arrive automatically via standard `apt update && apt upgrade`!

### Option A: Download GitHub-Attested Bootstrap Images *(Recommended — ~30 seconds)*

Download the verified 100% open-source, GitHub Actions-built bootstrap assets from **[GitHub Releases (`latest`)](https://github.com/jay0lee/nexus-player-linux/releases/latest)**:
```bash
mkdir -p dist
BASE="https://github.com/jay0lee/nexus-player-linux/releases/latest/download"
for f in fugu-uboot-standalone-oss.img initrd-ubuntu-fugu-oss.cpio.gz SHA256SUMS.txt; do
  curl -fL "$BASE/$f" -o "dist/$f"
done
VMLINUZ_NAME="$(awk '/vmlinuz-.*-fugu$/ {print $2}' dist/SHA256SUMS.txt | head -n 1)"
curl -fL "$BASE/$VMLINUZ_NAME" -o "dist/$VMLINUZ_NAME"
(cd dist && grep -E "standalone-oss|initrd-ubuntu|vmlinuz-" SHA256SUMS.txt | shasum -a 256 -c -)
```
*(Optional — verify cryptographic SLSA build provenance directly with GitHub CLI: `gh attestation verify dist/fugu-uboot-standalone-oss.img --repo jay0lee/nexus-player-linux`.)*

Proceed straight to **Step 4**.

<details>
<summary><strong>Option B: Compile U-Boot & Ubuntu Linux 7.0-fugu from Source (~10 minutes)</strong></summary>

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
   make -j$(nproc) NO_PYTHON=1 NO_SDL=1 u-boot.bin
   cd ../..
   ```
2. **Build Ubuntu 26.04 `linux-source-7.0.0` + `.ko` modules (on Ubuntu 26.04):**
   ```bash
   sudo apt-get update && sudo apt-get install -y linux-source-7.0.0
   mkdir -p build && tar -xjf /usr/src/linux-source-7.0.0/linux-source-7.0.0.tar.bz2 -C build
   cd build/linux-source-7.0.0
   patch -p1 < ../../kernel/patches/0001-fugu-moorefield-linux-7.0.patch
   cp ../../kernel/fugu-7.0.config .config
   make ARCH=x86_64 LOCALVERSION=-fugu olddefconfig
   make -j$(nproc) ARCH=x86_64 LOCALVERSION=-fugu KAFLAGS="-Wa,--divide" KCFLAGS="-Wa,--divide" bzImage modules
   cd ../..
   ```
3. **Assemble `./dist/`:**
   ```bash
   ./scripts/build_ubuntu_initrd.sh
   cp build/linux-source-7.0.0/arch/x86/boot/bzImage dist/vmlinuz-fugu
   cp initramfs-work/initrd-ubuntu-fugu.cpio.gz dist/initrd-ubuntu-fugu.cpio.gz
   python3 scripts/mkbootimg_fugu.py \
     --kernel dist/vmlinuz-fugu \
     --ramdisk dist/initrd-ubuntu-fugu.cpio.gz \
     --second build/u-boot/u-boot.bin \
     --cmdline "fugu_bootmode=emmc" \
     -o dist/fugu-uboot-standalone.img
   ```
   *(See [scripts/package_fugu_debs.sh](../scripts/package_fugu_debs.sh) and [open-rogue-fw/README.md](../open-rogue-fw/README.md) if you also want to build the `.deb` packages offline rather than pulling them from the APT repo.)*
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

After ~15 seconds, the Nexus Player boots into Linux `7.0` and exposes a **Micro-USB serial console** (`/dev/cu.usbmodem*` on macOS, `/dev/ttyACM0` on Linux) and **Micro-USB Ethernet** (`169.254.77.2` / `10.77.0.2`).

1. **Share internet from your host computer over Micro-USB** *(recommended, since `ubuntu-base` does not have `iw` or `wpasupplicant` installed yet)*:
   - **Linux host:** Replace `<usb-iface>` with the new USB Ethernet interface from `ip -br link` (e.g. `enx02f067000001`), and stop `ModemManager` if running so it does not probe `/dev/ttyACM0`:
     ```bash
     sudo systemctl stop ModemManager 2>/dev/null || true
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
   This installs `systemd`, `openssh-server`, `wpasupplicant`, `bluez`, `alsa-utils`, and **`fugu-support`** (which pulls `linux-image-fugu` and `xserver-xorg-video-fugu` directly from our GPG-signed APT repository), configures the default user (`fugu` / `fugu`), Micro-USB gadget (`fugu-usb-gadget.service`), `512 MiB` ZRAM swap, `schedutil` (`500 MHz – 1.833 GHz`), Wi-Fi tuning, the 1080p HDMI login banner, and the `FUGUTRY1` watchdog clear service, then **reboots hands-free into full Ubuntu 26.04 LTS** with 1080p@60Hz Atomic KMS + HDMI audio active.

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
Change your default password (`passwd`), and your base Ubuntu 26.04 LTS `x86_64` install is complete! If you are running the Nexus Player as a headless home server, you can stop right here — or continue to **Step 7** for a lightweight HDMI desktop.

*(Optional hardware verification: `fugu-support` includes test demos to confirm 1080p@60Hz KMS, PowerVR `G6430` 2D acceleration, and HDMI audio before installing a full desktop — run `speaker-test -D default -c 2 -t wav -l 1` for audio, or `sudo fugu-gui wayland-demo` followed by `sudo fugu-gui stop` for the 60 FPS graphics showcase.)*

---

## Step 7 (Optional): Install a Lightweight Desktop Environment

> [!IMPORTANT]
> **Avoid standard `ubuntu-desktop` (GNOME) and Snap browsers (`firefox` / `chromium`):**
> The Nexus Player has `1 GiB` of RAM (`+ 512 MiB` ZRAM), `~5.8 GiB` of usable eMMC root storage, and 2D hardware acceleration (no 3D OpenGL/Vulkan). Standard GNOME and Snap packages will exhaust RAM and disk space. Instead, use `--no-install-recommends` with **Labwc**, **LXQt (Lubuntu)**, or **XFCE (Xubuntu)** below, paired with native `.deb` browsers.

### Option A: Labwc Wayland Desktop + Lightweight Browser *(Recommended — `~175 MiB` Idle RAM)*

`labwc` is a fast, Openbox-style stacking Wayland compositor that renders directly into zero-copy `1080p@60Hz` KMS scanout buffers (`WLR_RENDERER=pixman`) using the hardware `64x64` cursor plane, paired with `waybar` (top panel), `fuzzel` (app launcher), `foot` (terminal), `pcmanfm` (file manager), and lightweight native `.deb` browsers (`netsurf-gtk` and `luakit`). The entire OS + desktop + both browsers uses only **`~1.2 GiB`** of disk space, leaving **`4.3 GiB` free** on internal eMMC:

```bash
sudo apt update
sudo apt install -y --no-install-recommends \
  libpam-systemd seatd greetd tuigreet \
  labwc waybar fuzzel swaybg foot pcmanfm \
  netsurf-gtk luakit \
  fonts-dejavu-core fonts-liberation2 fonts-font-awesome adwaita-icon-theme
sudo usermod -aG video,render,input,audio "$USER"
```

Create a clean default desktop configuration (`~/.config/labwc/`) with a top status bar, keyboard launcher (`Super` or `Alt+Space`), and a full right-click desktop menu (usable with just a USB/Bluetooth mouse):

```bash
mkdir -p ~/.config/labwc

cat > ~/.config/labwc/environment << 'EOF'
LANG=C.UTF-8
WLR_RENDERER=pixman
XDG_CURRENT_DESKTOP=wlroots
QT_QPA_PLATFORM=wayland
WEBKIT_DISABLE_COMPOSITING_MODE=1
EOF

cat > ~/.config/labwc/autostart << 'EOF'
swaybg -c '#0f172a' >/dev/null 2>&1 &
waybar >/dev/null 2>&1 &
EOF
chmod +x ~/.config/labwc/autostart

cat > ~/.config/labwc/menu.xml << 'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<openbox_menu>
  <menu id="root-menu" label="Nexus Player">
    <item label="App Launcher (Fuzzel)"><action name="Execute" command="fuzzel" /></item>
    <item label="Web Browser (NetSurf — Ultra Light)"><action name="Execute" command="netsurf-gtk" /></item>
    <item label="Web Browser (Luakit — HTML5/JS)"><action name="Execute" command="luakit" /></item>
    <item label="Terminal (Foot)"><action name="Execute" command="foot" /></item>
    <item label="File Manager (PCManFM)"><action name="Execute" command="pcmanfm" /></item>
    <separator />
    <item label="Reconfigure Labwc"><action name="Reconfigure" /></item>
    <item label="Log Out"><action name="Exit" /></item>
  </menu>
</openbox_menu>
EOF
```

Enable `greetd` to start on HDMI at boot (uncomment the `[initial_session]` block if you want the Nexus Player to boot straight into the desktop on a TV without needing a keyboard to log in):

```bash
sudo tee /etc/greetd/config.toml > /dev/null << 'EOF'
[terminal]
vt = 7

[default_session]
command = "tuigreet --time --remember --cmd 'env WLR_RENDERER=pixman labwc'"
user = "_greetd"

# Optional: auto-login straight into Labwc on boot
# [initial_session]
# command = "env WLR_RENDERER=pixman labwc"
# user = "fugu"
EOF
sudo systemctl enable --now greetd
```

### Option B: Minimal Lubuntu / LXQt Desktop (`X11` — `~240 MiB` Idle RAM)

Installs a minimal LXQt desktop on Xorg (avoiding the `4+ GiB` full `lubuntu-desktop` metapackage), automatically using our hardware-accelerated `xserver-xorg-video-fugu` PowerVR `G6430` 2D EXA driver:

```bash
sudo apt update
sudo apt install -y --no-install-recommends \
  libpam-systemd xserver-xorg-core xserver-xorg-input-libinput xinit x11-xserver-utils \
  lightdm lightdm-gtk-greeter \
  lxqt-core openbox qterminal pcmanfm-qt featherpad \
  netsurf-gtk luakit fonts-dejavu-core fonts-liberation2 adwaita-icon-theme
sudo systemctl enable --now lightdm
```

### Option C: Minimal Xubuntu / XFCE Desktop (`X11` — `~270 MiB` Idle RAM)

Installs a classic XFCE desktop on Xorg (avoiding the `4+ GiB` full `xubuntu-desktop` metapackage), accelerated by `xserver-xorg-video-fugu`:

```bash
sudo apt update
sudo apt install -y --no-install-recommends \
  libpam-systemd xserver-xorg-core xserver-xorg-input-libinput xinit x11-xserver-utils \
  lightdm lightdm-gtk-greeter \
  xfce4 xfce4-terminal thunar mousepad \
  netsurf-gtk luakit fonts-dejavu-core fonts-liberation2 adwaita-icon-theme
sudo systemctl enable --now lightdm
```
*(Tip for XFCE: in **Settings → Window Manager Tweaks → Compositor**, uncheck **Enable display compositing** for the snappiest hardware 2D window movement.)*

### Choosing a Native `.deb` Browser on `1 GiB` RAM

- **`netsurf-gtk`** *(included above, `~35 MiB` RAM)*: Instant launch and ultra-low memory usage; great for documentation, news, Wikipedia, and local LAN dashboards.
- **`luakit`** *(included above, `~120–220 MiB` RAM)*: Lightweight WebKitGTK browser with modern HTML5/JavaScript support (set `WEBKIT_DISABLE_COMPOSITING_MODE=1` as shown above).
- **`falkon`** *(`sudo apt install --no-install-recommends falkon`, `~280–400 MiB` RAM)*: Full Chromium/QtWebEngine `.deb` browser (no Snap) when full web-app compatibility is needed — stick to 1–2 open tabs at a time (`--disable-gpu`).

### Upgrading an Existing `v1.x` Installation to the APT Repository

If you installed `v1.0.0` or `v1.1.0` earlier, add the GPG-signed APT repository once to switch onto the Ubuntu `7.0` kernel track and receive automatic weekly `apt` updates:
```bash
curl -fsSL https://jay0lee.github.io/nexus-player-linux/apt/fugu-archive-keyring.gpg \
  | sudo tee /usr/share/keyrings/fugu-archive-keyring.gpg >/dev/null
echo "deb [arch=amd64 signed-by=/usr/share/keyrings/fugu-archive-keyring.gpg] https://jay0lee.github.io/nexus-player-linux/apt resolute main" \
  | sudo tee /etc/apt/sources.list.d/nexus-player-linux.list
sudo apt update && sudo apt install -y fugu-support
sudo usermod -aG audio,video,render "$USER"
sudo reboot
```
From then on, standard `sudo apt update && sudo apt upgrade` keeps your kernel and drivers up to date automatically.

---

## Restoring Stock Android

Because `boot0`, `boot1`, `fastboot`, `recovery`, and `factory` are never modified, you can revert to stock Android at any time by booting TWRP and restoring your `backups/boot.img`:
```bash
fastboot boot twrp-3.4.0-0-fugu.img
adb push backups/boot.img /tmp/boot.img
adb shell "dd if=/tmp/boot.img of=/dev/block/mmcblk0p1 bs=4096 conv=fsync"
```
