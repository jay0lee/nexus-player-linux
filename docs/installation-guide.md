# Installation Guide: Nexus Player → Ubuntu 26.04 LTS Desktop & Server

Follow these **4 linear steps** (plus an optional **Step 5** if you want a lightweight desktop) — there is no jumping around or manual serial scripting.

---

## Prerequisites

- **Hardware:** ASUS/Google Nexus Player (`fugu`), power adapter, and a Micro-USB data cable plugged into your Linux or macOS computer (an HDMI monitor/TV is optional for server setups).
- **Host Tools:** `adb`, `fastboot`, `curl`, `cpio`, `gzip`.

Clone this repository and download the official **[TWRP `3.4.0-0` for Nexus Player (`fugu`)](https://dl.twrp.me/fugu/twrp-3.4.0-0-fugu.img.html)** image (booted temporarily in RAM for backup and installation — never permanently flashed):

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
2. Verify Fastboot sees the device, unlock it *(if not already unlocked — wipes Android userdata)*, and boot TWRP into RAM:
   ```bash
   fastboot devices
   fastboot oem unlock
   fastboot boot twrp-3.4.0-0-fugu.img
   ```

---

## Step 2: Back Up Your Device & Flash Ubuntu 26.04 LTS

> [!CAUTION]
> Keep the generated `backups/` folder safe — it contains your device's unique `factory` partition and stock `boot.img` so you can restore stock Android at any time.

Run the all-in-one TWRP preparation script:

```bash
./scripts/prepare_emmc_in_twrp.sh
```

This single command automatically:
1. **Backs up** all critical stock partitions (`boot`, `recovery`, `fastboot`, `factory`, `boot0`, `boot1`, GPT) into `./backups/`.
2. **Extracts** your device's proprietary Broadcom Wi-Fi calibration (`bcmdhd.cal`), MAC address (`mac.txt`), and Bluetooth patch (`BCM4350C0.hcd`) into `./brcm-firmware/` and fetches mainline `cyfmac4354-sdio.{bin,clm_blob}` from `kernel.org`.
3. **Downloads & SHA-256-verifies** the latest GitHub-attested bootstrap images (`./dist/`) and official `ubuntu-base-26.04-base-amd64.tar.gz` *(or uses your locally compiled images if `./dist/` is already populated — see below)*.
4. **Formats** `mmcblk0p11` (`5.8 GiB` ext4), writes the first-boot setup, flashes U-Boot to `mmcblk0p1`, and reboots.

*(If `droidboot` pauses once at the Fastboot screen after rebooting out of TWRP, run `fastboot continue`.)*

<details>
<summary><strong>Optional: Compile U-Boot, Ubuntu Linux 7.0-fugu & .deb Packages from Source (~10 minutes)</strong></summary>

If you prefer compiling everything yourself instead of using the GitHub Actions-built binaries, populate `./dist/` **before** running `./scripts/prepare_emmc_in_twrp.sh`:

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
2. **Build Ubuntu 26.04 `linux-source-7.0.0` + `open-rogue-fw` (on Ubuntu 26.04):**
   ```bash
   sudo apt-get update && sudo apt-get install -y linux-source-7.0.0 busybox-static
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
   *(See [scripts/package_fugu_debs.sh](../scripts/package_fugu_debs.sh) and [open-rogue-fw/README.md](../open-rogue-fw/README.md) if you also want to build the `.deb` packages offline into `./dist/*.deb`.)*
</details>

---

## Step 3: Enable USB Internet Sharing (Hands-Free First-Boot Setup)

After ~15 seconds, the Nexus Player boots into Linux `7.0` and exposes a **Micro-USB Ethernet** interface (`Nexus Player Ubuntu`) to your computer.

Enable internet sharing from your host computer over Micro-USB:

- **Linux host:** Replace `<usb-iface>` with the new USB Ethernet interface shown in `ip -br link` (e.g. `enx02f067000001`):
  ```bash
  sudo ip addr replace 10.77.0.1/24 dev <usb-iface>
  sudo ip link set <usb-iface> up
  sudo sysctl -w net.ipv4.ip_forward=1
  sudo iptables -t nat -A POSTROUTING -s 10.77.0.0/24 -j MASQUERADE
  ```
- **macOS host:** Open **System Settings → General → Sharing → Internet Sharing**, share your active Wi-Fi/Ethernet connection **To computers using: Nexus Player Ubuntu**, and toggle **Internet Sharing** on.

**No serial typing is needed:** As soon as internet is reachable over Micro-USB (`10.77.0.1` or macOS `192.168.2.1`), the Nexus Player **automatically** syncs its RTC clock, installs standard **`ubuntu-minimal`** + **`fugu-support`** (`linux-image-fugu`, `xserver-xorg-video-fugu`, `initramfs-tools`, `systemd-zram-generator`, `systemd-timesyncd`, `netplan.io`, `openssh-server`, `wpasupplicant`, `bluez`, `alsa-utils`) while streaming progress live on HDMI (and `/dev/ttyACM0` / `/dev/cu.usbmodem*`), builds a native Ubuntu `initramfs`, and **reboots hands-free (~2–3 minutes total)** into full Ubuntu 26.04 LTS!

---

## Step 4: Connect Over SSH & Configure Wi-Fi (Netplan)

Once rebooted (~20 seconds), SSH in over Micro-USB (default login: **`fugu`** / **`fugu`**):

```bash
# Linux host
ssh fugu@10.77.0.2

# macOS host (with Internet Sharing enabled — or use 169.254.77.2 via ssh -B <iface>)
ssh fugu@192.168.2.2
```

Change your default password (`passwd`), and configure WPA2 Wi-Fi using standard **Ubuntu Netplan** (storing only a one-way PBKDF2 64-hex PSK, never your plaintext passphrase):

```bash
# 1. Generate the 64-hex-character PSK (copy ONLY the un-commented 64-hex psk=... value)
wpa_passphrase "YOUR_WIFI_SSID"

# 2. Create /etc/netplan/50-wifi.yaml (chmod 600) and apply
sudo tee /etc/netplan/50-wifi.yaml > /dev/null << 'EOF'
network:
  version: 2
  renderer: networkd
  wifis:
    wlan0:
      dhcp4: true
      dhcp4-overrides:
        route-metric: 100
      optional: true
      access-points:
        "YOUR_WIFI_SSID":
          auth:
            key-management: psk
            password: <PASTE_64_HEX_PSK_HERE>
EOF
sudo chmod 600 /etc/netplan/50-wifi.yaml
sudo netplan apply
```

Your base Ubuntu 26.04 LTS `x86_64` install is now complete! If you are running the Nexus Player as a headless server, you can stop right here — or continue to **Step 5** for a lightweight HDMI desktop.

*(Optional hardware verification: `fugu-support` includes test demos to confirm 1080p@60Hz KMS, PowerVR `G6430` 2D/3D acceleration, and HDMI audio — run `speaker-test -D default -c 2 -t wav -l 1` for audio, or `sudo fugu-gui wayland-3d` / `sudo fugu-gui wayland-demo` followed by `sudo fugu-gui stop` for the live 3D Vulkan/OpenGL ES and 60 FPS 2D showcases.)*

---

## Step 5 (Optional): Install a Lightweight Desktop Environment

> [!IMPORTANT]
> **Avoid standard `ubuntu-desktop` (GNOME) and Snap browsers (`firefox` / `chromium`):**
> The Nexus Player has `1 GiB` of RAM (`+ ~512 MiB` ZRAM) and `~5.8 GiB` of usable eMMC root storage. While full PowerVR `G6430` 2D (`TLA`) and 3D (`Vulkan 1.2` + `Zink` OpenGL `3.2` / OpenGL ES `3.1`) GPU acceleration are included in `fugu-support`, full GNOME and Snap packages will exhaust RAM and disk space. Instead, use `--no-install-recommends` with **Labwc**, **LXQt (Lubuntu)**, or **XFCE (Xubuntu)** below, paired with native `.deb` browsers.

### Option A: Labwc GPU-Accelerated Wayland Desktop + Lightweight Browser *(Recommended — `~190–275 MiB` Idle RAM)*

`labwc` is a fast, Openbox-style stacking Wayland compositor that composites at `1080p@60Hz` on the PowerVR `G6430` (`WLR_RENDERER=gles2` over Zink/Vulkan, or `WLR_RENDERER=pixman` if you want minimal VRAM footprint) using the hardware `64x64` cursor plane, paired with `waybar` (top panel), `fuzzel` (app launcher), `foot` (terminal), `pcmanfm` (file manager), and lightweight native `.deb` browsers (`netsurf-gtk` and `luakit`). The entire OS + desktop + both browsers uses only **`~1.3 GiB`** of disk space, leaving **`>4.2 GiB` free** on internal eMMC:

```bash
sudo apt update
sudo apt install -y --no-install-recommends \
  seatd greetd tuigreet \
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
WLR_RENDERER=gles2
MESA_LOADER_DRIVER_OVERRIDE=zink
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/fugu_powervr_icd.x86_64.json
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

Enable `greetd` to start on HDMI at boot (uncomment `[initial_session]` if you want the Nexus Player to boot straight into the desktop on a TV without needing a keyboard to log in):

```bash
sudo tee /etc/greetd/config.toml > /dev/null << 'EOF'
[terminal]
vt = 7

[default_session]
command = "tuigreet --time --remember --cmd 'env WLR_RENDERER=gles2 labwc'"
user = "_greetd"

# Optional: auto-login straight into Labwc on boot
# [initial_session]
# command = "env WLR_RENDERER=gles2 labwc"
# user = "fugu"
EOF
sudo systemctl enable greetd
sudo systemctl restart "user@$(id -u).service" greetd
```

### Option B: Minimal Lubuntu / LXQt Desktop (`X11` — `~240 MiB` Idle RAM)

Installs a minimal LXQt desktop on Xorg (avoiding the `4+ GiB` full `lubuntu-desktop` metapackage), automatically using our hardware-accelerated `xserver-xorg-video-fugu` PowerVR `G6430` 2D EXA driver:

```bash
sudo apt update
sudo apt install -y --no-install-recommends \
  xserver-xorg-core xserver-xorg-input-libinput xinit x11-xserver-utils \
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
  xserver-xorg-core xserver-xorg-input-libinput xinit x11-xserver-utils \
  lightdm lightdm-gtk-greeter \
  xfce4 xfce4-terminal thunar mousepad \
  netsurf-gtk luakit fonts-dejavu-core fonts-liberation2 adwaita-icon-theme
sudo systemctl enable --now lightdm
```
*(Tip for XFCE: in **Settings → Window Manager Tweaks → Compositor**, uncheck **Enable display compositing** for the snappiest hardware 2D window movement.)*

### Choosing a Native `.deb` Browser on `1 GiB` RAM

- **`netsurf-gtk`** *(included above, `~35 MiB` RAM)*: Instant launch and ultra-low memory usage; great for documentation, news, Wikipedia, and local LAN dashboards.
- **`luakit`** *(included above, `~120–220 MiB` RAM)*: Lightweight WebKitGTK browser with modern HTML5/JavaScript support (`WEBKIT_DISABLE_COMPOSITING_MODE=1`).
- **`falkon`** *(`sudo apt install --no-install-recommends falkon`, `~280–400 MiB` RAM)*: Full Chromium/QtWebEngine `.deb` browser (no Snap) when full web-app compatibility is needed — stick to 1–2 open tabs at a time (`--disable-gpu`).

---

## Restoring Stock Android

Because `boot0`, `boot1`, `fastboot`, `recovery`, and `factory` are never modified, you can revert to stock Android at any time by booting TWRP and restoring your `backups/boot.img`:

```bash
fastboot boot twrp-3.4.0-0-fugu.img
adb push backups/boot.img /tmp/boot.img
adb shell "dd if=/tmp/boot.img of=/dev/block/mmcblk0p1 bs=4096 conv=fsync"
```
