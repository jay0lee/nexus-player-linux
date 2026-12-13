#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only OR MIT
# Build standard Ubuntu 26.04 LTS (resolute) .deb packages for Nexus Player (fugu):
#   1. linux-image-<krel>      (Ubuntu 7.0 kernel + in-tree modules + extra/fugu_rgx_drm.ko)
#   2. linux-image-fugu        (Kernel metapackage tracking the latest linux-image-<krel>)
#   3. xserver-xorg-video-fugu (Clean-room Xorg KMS/EXA 2D driver fugu_drv.so)
#   4. fugu-support            (Board support: initramfs/kernel hooks, systemd/udev/zram units, APT keyring, tools)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
KDIR="${KDIR:-}"
PREBUILT_KSTAGE="${PREBUILT_KSTAGE:-}"
if [ -z "$KDIR" ] && [ -z "$PREBUILT_KSTAGE" ]; then
  echo "ERROR: Must set KDIR (or PREBUILT_KSTAGE)" >&2
  exit 1
fi
if [ -z "$PREBUILT_KSTAGE" ]; then
  KMOD_KO="${KMOD_KO:?Must set KMOD_KO to built fugu_rgx_drm.ko}"
fi
USERSPACE_DIR="${USERSPACE_DIR:?Must set USERSPACE_DIR containing fugu_drv.so and fugu_* tools}"
FW_DIR="${FW_DIR:?Must set FW_DIR containing open-rogue-fw-1.72.4.12.ldr and rogue_1.72.4.12_v1.fw}"
UBUNTU_KVER="${UBUNTU_KVER:?Must set UBUNTU_KVER (e.g. 7.0.0-48.48)}"
PKG_REV="${PKG_REV:-1}"
SUPPORT_VER="${SUPPORT_VER:-2.1.0-1}"
OUT_DIR="${OUT_DIR:-$ROOT_DIR/dist}"
WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

mkdir -p "$OUT_DIR"
if [ -n "$PREBUILT_KSTAGE" ]; then
  KREL="$(ls -1 "$PREBUILT_KSTAGE/lib/modules" | head -n 1)"
else
  KREL="$(cat "$KDIR/include/config/kernel.release")"
fi
KPKG_VER="${UBUNTU_KVER}+fugu${PKG_REV}"

echo "=== [1/4] Packaging linux-image-${KREL} (${KPKG_VER}) ==="
KSTAGE="$WORK_DIR/linux-image-${KREL}"
mkdir -p "$KSTAGE/boot" "$KSTAGE/DEBIAN" "$KSTAGE/lib/modules/${KREL}/extra"

if [ -n "$PREBUILT_KSTAGE" ]; then
  cp -a "$PREBUILT_KSTAGE/boot/." "$KSTAGE/boot/"
  cp -a "$PREBUILT_KSTAGE/lib/." "$KSTAGE/lib/"
else
  make -C "$KDIR" ARCH=x86_64 INSTALL_MOD_PATH="$KSTAGE" INSTALL_MOD_STRIP=1 modules_install
  rm -f "$KSTAGE/lib/modules/${KREL}/build" "$KSTAGE/lib/modules/${KREL}/source"

  install -m 0644 "$KDIR/arch/x86/boot/bzImage" "$KSTAGE/boot/vmlinuz-${KREL}"
  install -m 0644 "$KDIR/System.map" "$KSTAGE/boot/System.map-${KREL}"
  install -m 0644 "$KDIR/.config" "$KSTAGE/boot/config-${KREL}"

  install -m 0644 "$KMOD_KO" "$KSTAGE/lib/modules/${KREL}/extra/fugu_rgx_drm.ko"
  strip --strip-debug "$KSTAGE/lib/modules/${KREL}/extra/fugu_rgx_drm.ko"
  KMOD_DIR="$(dirname "$KMOD_KO")"
  for extra_ko in fugu_led.ko fugu_it8566_cec.ko; do
    if [ -f "$KMOD_DIR/$extra_ko" ]; then
      install -m 0644 "$KMOD_DIR/$extra_ko" "$KSTAGE/lib/modules/${KREL}/extra/$extra_ko"
      strip --strip-debug "$KSTAGE/lib/modules/${KREL}/extra/$extra_ko"
    fi
  done
fi

K_INSTALLED_KB="$(du -sk "$KSTAGE" | awk '{print $1}')"
cat > "$KSTAGE/DEBIAN/control" << EOF
Package: linux-image-${KREL}
Version: ${KPKG_VER}
Section: kernel
Priority: optional
Architecture: amd64
Installed-Size: ${K_INSTALLED_KB}
Maintainer: Nexus Player Mainline Linux <fugu@localhost>
Provides: linux-image, kvm-modules, wireguard-modules, fuse-module
Replaces: fugu-graphics-audio (<< 2.0.0)
Description: Ubuntu 26.04 Linux ${KREL} kernel & GPU/HDMI-audio modules for Nexus Player
 Built from Ubuntu's official linux-source-7.0.0 (${UBUNTU_KVER}) with
 Intel Moorefield (Atom Z3560) platform support, Ubuntu AppArmor 4 LSM,
 500-1833 MHz intel_pstate scaling, DWC3 Micro-USB composite gadget,
 Broadcom BCM4354 Wi-Fi/BT, modular ALSA sound, and the clean-room Dual
 MIT/GPLv2 PowerVR G6430 Atomic KMS + 2D TLA + 3D/Compute (drm/imagination
 UAPI) + HAD v1 HDMI audio driver (fugu_rgx_drm.ko with embedded
 open-rogue-fw META2 firmware).
EOF

cat > "$KSTAGE/DEBIAN/postinst" << EOF
#!/bin/sh
set -e
if [ "\$1" = "configure" ]; then
    depmod -a "${KREL}" || true
    if [ -d /etc/kernel/postinst.d ]; then
        DEB_MAINT_PARAMS="\$*" run-parts --report --exit-on-error \
            --arg="${KREL}" --arg="/boot/vmlinuz-${KREL}" /etc/kernel/postinst.d
    else
        [ -f /boot/vmlinuz ] && cp -f /boot/vmlinuz /boot/vmlinuz.old || true
        cp -f "/boot/vmlinuz-${KREL}" /boot/vmlinuz.new
        sync
        mv -f /boot/vmlinuz.new /boot/vmlinuz
        sync
    fi
fi
exit 0
EOF

cat > "$KSTAGE/DEBIAN/postrm" << EOF
#!/bin/sh
set -e
if [ "\$1" = "remove" ] || [ "\$1" = "purge" ]; then
    rm -f "/boot/initrd.img-${KREL}"
    if [ -d /etc/kernel/postrm.d ]; then
        DEB_MAINT_PARAMS="\$*" run-parts --report --exit-on-error \
            --arg="${KREL}" --arg="/boot/vmlinuz-${KREL}" /etc/kernel/postrm.d || true
    fi
fi
if [ -d "/lib/modules/${KREL}" ]; then
    depmod -a "${KREL}" || true
fi
exit 0
EOF
chmod 0755 "$KSTAGE/DEBIAN/postinst" "$KSTAGE/DEBIAN/postrm"
find "$KSTAGE" -type d -exec chmod 0755 {} +
dpkg-deb -Zgzip --build --root-owner-group "$KSTAGE" \
  "$OUT_DIR/linux-image-${KREL}_${KPKG_VER}_amd64.deb"

echo "=== [2/4] Packaging linux-image-fugu (${KPKG_VER}) ==="
MSTAGE="$WORK_DIR/linux-image-fugu"
mkdir -p "$MSTAGE/DEBIAN" "$MSTAGE/usr/share/doc/linux-image-fugu"
printf "Nexus Player Linux kernel metapackage (${KREL} / ${KPKG_VER})\n" \
  > "$MSTAGE/usr/share/doc/linux-image-fugu/README"
chmod 0644 "$MSTAGE/usr/share/doc/linux-image-fugu/README"

cat > "$MSTAGE/DEBIAN/control" << EOF
Package: linux-image-fugu
Version: ${KPKG_VER}
Section: kernel
Priority: optional
Architecture: amd64
Installed-Size: 16
Depends: linux-image-${KREL} (= ${KPKG_VER})
Maintainer: Nexus Player Mainline Linux <fugu@localhost>
Description: Latest Ubuntu 26.04 Linux kernel for ASUS/Google Nexus Player (fugu)
 Metapackage that always depends on the latest Moorefield-patched Ubuntu 26.04
 Linux 7.0 kernel image and PowerVR G6430 KMS/2D/3D/Compute/HDMI-audio modules.
EOF
find "$MSTAGE" -type d -exec chmod 0755 {} +
dpkg-deb -Zgzip --build --root-owner-group "$MSTAGE" \
  "$OUT_DIR/linux-image-fugu_${KPKG_VER}_amd64.deb"

echo "=== [3/4] Packaging xserver-xorg-video-fugu (${SUPPORT_VER}) ==="
XSTAGE="$WORK_DIR/xserver-xorg-video-fugu"
mkdir -p "$XSTAGE/DEBIAN" "$XSTAGE/usr/lib/xorg/modules/drivers" "$XSTAGE/etc/X11/xorg.conf.d"

install -m 0644 "$USERSPACE_DIR/fugu_drv.so" "$XSTAGE/usr/lib/xorg/modules/drivers/fugu_drv.so"
install -m 0644 "$ROOT_DIR/open-rogue-fw/xorg-driver-fugu/20-fugu-rgx.conf" \
  "$XSTAGE/etc/X11/xorg.conf.d/20-fugu-rgx.conf"

cat > "$XSTAGE/DEBIAN/conffiles" << 'EOF'
/etc/X11/xorg.conf.d/20-fugu-rgx.conf
EOF

X_INSTALLED_KB="$(du -sk "$XSTAGE" | awk '{print $1}')"
cat > "$XSTAGE/DEBIAN/control" << EOF
Package: xserver-xorg-video-fugu
Version: ${SUPPORT_VER}
Section: x11
Priority: optional
Architecture: amd64
Installed-Size: ${X_INSTALLED_KB}
Depends: libc6, libdrm2
Recommends: xserver-xorg-core
Conflicts: fugu-graphics-audio (<< 2.0.0)
Replaces: fugu-graphics-audio (<< 2.0.0)
Maintainer: Nexus Player Mainline Linux <fugu@localhost>
Description: X.Org X server -- ASUS/Google Nexus Player PowerVR G6430 KMS/EXA driver
 Clean-room Dual MIT/GPLv2 Xorg 21.1+ Atomic KMS + 64x64 HW cursor + PowerVR
 G6430 2D TLA EXA video driver (fugu_drv.so) for Intel Moorefield (8086:1480).
EOF
find "$XSTAGE" -type d -exec chmod 0755 {} +
dpkg-deb -Zgzip --build --root-owner-group "$XSTAGE" \
  "$OUT_DIR/xserver-xorg-video-fugu_${SUPPORT_VER}_amd64.deb"

echo "=== [4/4] Packaging fugu-support (${SUPPORT_VER}) ==="
SSTAGE="$WORK_DIR/fugu-support"
mkdir -p \
  "$SSTAGE/DEBIAN" \
  "$SSTAGE/etc/apt/sources.list.d" \
  "$SSTAGE/etc/environment.d" \
  "$SSTAGE/etc/initramfs-tools/conf.d" \
  "$SSTAGE/etc/kernel/postinst.d" \
  "$SSTAGE/etc/initramfs/post-update.d" \
  "$SSTAGE/etc/modprobe.d" \
  "$SSTAGE/etc/profile.d" \
  "$SSTAGE/lib/firmware/powervr" \
  "$SSTAGE/usr/libexec" \
  "$SSTAGE/usr/lib/modules-load.d" \
  "$SSTAGE/usr/lib/systemd/system" \
  "$SSTAGE/usr/lib/systemd/zram-generator.conf.d" \
  "$SSTAGE/usr/lib/tmpfiles.d" \
  "$SSTAGE/usr/lib/udev/rules.d" \
  "$SSTAGE/usr/lib/x86_64-linux-gnu/fugu" \
  "$SSTAGE/usr/local/bin" \
  "$SSTAGE/usr/share/initramfs-tools/hooks" \
  "$SSTAGE/usr/share/keyrings" \
  "$SSTAGE/usr/share/open-rogue-fw" \
  "$SSTAGE/usr/share/vulkan/icd.d"

# 1. Default ALSA HDMI audio (card 0 priority) & signed APT repo
install -m 0644 "$ROOT_DIR/open-rogue-fw/xorg-driver-fugu/asound-fugu.conf" "$SSTAGE/etc/asound.conf"
cat > "$SSTAGE/etc/modprobe.d/fugu-alsa.conf" << 'EOF'
options snd_intel_sst_acpi index=2
EOF
chmod 0644 "$SSTAGE/etc/modprobe.d/fugu-alsa.conf"
install -m 0644 "$ROOT_DIR/apt/fugu-archive-keyring.gpg" \
  "$SSTAGE/usr/share/keyrings/fugu-archive-keyring.gpg"
cat > "$SSTAGE/etc/apt/sources.list.d/nexus-player-linux.list" << 'EOF'
deb [arch=amd64 signed-by=/usr/share/keyrings/fugu-archive-keyring.gpg] https://jay0lee.github.io/nexus-player-linux/apt resolute main
EOF
chmod 0644 "$SSTAGE/etc/apt/sources.list.d/nexus-player-linux.list"

# 2. Native Ubuntu initramfs-tools configuration & U-Boot /boot sync hooks
cat > "$SSTAGE/etc/initramfs-tools/conf.d/fugu.conf" << 'EOF'
MODULES=dep
COMPRESS=zstd
EOF
chmod 0644 "$SSTAGE/etc/initramfs-tools/conf.d/fugu.conf"

cat > "$SSTAGE/usr/share/initramfs-tools/hooks/fugu-brcm-firmware" << 'EOF'
#!/bin/sh
[ "$1" = "prereqs" ] && exit 0
. /usr/share/initramfs-tools/hook-functions
for f in /lib/firmware/brcm/* /usr/lib/firmware/brcm/*; do
    if [ -f "$f" ]; then
        copy_file firmware "$f" "/lib/firmware/brcm/$(basename "$f")" || true
    fi
done
for f in /lib/firmware/powervr/* /usr/lib/firmware/powervr/*; do
    if [ -f "$f" ]; then
        copy_file firmware "$f" "/lib/firmware/powervr/$(basename "$f")" || true
    fi
done
exit 0
EOF
chmod 0755 "$SSTAGE/usr/share/initramfs-tools/hooks/fugu-brcm-firmware"

cat > "$SSTAGE/etc/kernel/postinst.d/zz-fugu-uboot" << 'EOF'
#!/bin/sh
set -e
KVER="$1"
VMLINUZ="${2:-/boot/vmlinuz-${KVER}}"
if [ -f "$VMLINUZ" ]; then
    [ -f /boot/vmlinuz ] && cp -f /boot/vmlinuz /boot/vmlinuz.old || true
    cp -f "$VMLINUZ" /boot/vmlinuz.new
    sync
    mv -f /boot/vmlinuz.new /boot/vmlinuz
fi
if [ -f "/boot/initrd.img-${KVER}" ]; then
    [ -f /boot/initrd.img ] && cp -f /boot/initrd.img /boot/initrd.img.old || true
    cp -f "/boot/initrd.img-${KVER}" /boot/initrd.img.new
    sync
    mv -f /boot/initrd.img.new /boot/initrd.img
fi
sync
EOF
chmod 0755 "$SSTAGE/etc/kernel/postinst.d/zz-fugu-uboot"

cat > "$SSTAGE/etc/initramfs/post-update.d/zz-fugu-uboot" << 'EOF'
#!/bin/sh
set -e
KVER="$1"
INITRD="$2"
LATEST_KVER="$(ls -1 /boot/vmlinuz-*-fugu 2>/dev/null | sed 's#^/boot/vmlinuz-##' | sort -V | tail -n 1 || true)"
if [ -n "$INITRD" ] && [ -f "$INITRD" ] && { [ -z "$LATEST_KVER" ] || [ "$KVER" = "$LATEST_KVER" ]; }; then
    [ -f /boot/initrd.img ] && cp -f /boot/initrd.img /boot/initrd.img.old || true
    cp -f "$INITRD" /boot/initrd.img.new
    sync
    mv -f /boot/initrd.img.new /boot/initrd.img
    sync
fi
EOF
chmod 0755 "$SSTAGE/etc/initramfs/post-update.d/zz-fugu-uboot"

# 3. Standard systemd / udev / tmpfiles / zram-generator board configurations
cat > "$SSTAGE/usr/lib/modules-load.d/fugu.conf" << 'EOF'
fugu_rgx_drm
fugu_led
fugu_it8566_cec
bnep
uhid
EOF
chmod 0644 "$SSTAGE/usr/lib/modules-load.d/fugu.conf"

cat > "$SSTAGE/usr/lib/tmpfiles.d/fugu-hardware.conf" << 'EOF'
w /sys/kernel/reboot/type - - - - pci
w /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor - - - - schedutil
w /sys/devices/system/cpu/cpu1/cpufreq/scaling_governor - - - - schedutil
w /sys/devices/system/cpu/cpu2/cpufreq/scaling_governor - - - - schedutil
w /sys/devices/system/cpu/cpu3/cpufreq/scaling_governor - - - - schedutil
EOF
chmod 0644 "$SSTAGE/usr/lib/tmpfiles.d/fugu-hardware.conf"

cat > "$SSTAGE/usr/lib/systemd/zram-generator.conf.d/fugu.conf" << 'EOF'
[zram0]
zram-size = ram / 2
compression-algorithm = zstd
swap-priority = 100
EOF
chmod 0644 "$SSTAGE/usr/lib/systemd/zram-generator.conf.d/fugu.conf"

cat > "$SSTAGE/usr/lib/udev/rules.d/85-fugu-wifi.rules" << 'EOF'
ACTION=="add", SUBSYSTEM=="net", KERNEL=="wlan0", RUN+="/usr/sbin/iw dev wlan0 set power_save off"
EOF
chmod 0644 "$SSTAGE/usr/lib/udev/rules.d/85-fugu-wifi.rules"

cat > "$SSTAGE/usr/libexec/fugu-usb-gadget" << 'EOF'
#!/bin/sh
mountpoint -q /sys/kernel/config || mount -t configfs configfs /sys/kernel/config 2>/dev/null || true
UDC=$(ls /sys/class/udc 2>/dev/null | head -n 1)
[ -n "$UDC" ] || exit 0
G=/sys/kernel/config/usb_gadget/fugu
mkdir -p "$G/strings/0x409" "$G/configs/c.1/strings/0x409"
echo 0x1d6b > "$G/idVendor"
echo 0x0104 > "$G/idProduct"
echo 0x0200 > "$G/bcdUSB"
echo 0xef   > "$G/bDeviceClass"
echo 0x02   > "$G/bDeviceSubClass"
echo 0x01   > "$G/bDeviceProtocol"
echo "FUGU0001"             > "$G/strings/0x409/serialnumber"
echo "ASUS/Google"          > "$G/strings/0x409/manufacturer"
echo "Nexus Player Ubuntu"  > "$G/strings/0x409/product"
echo "ACM+NCM"              > "$G/configs/c.1/strings/0x409/configuration"
echo 500                    > "$G/configs/c.1/MaxPower"
mkdir -p "$G/functions/acm.usb0" 2>/dev/null && ln -sf "$G/functions/acm.usb0" "$G/configs/c.1/" || true
if mkdir -p "$G/functions/ncm.usb0" 2>/dev/null; then
  echo "02:f0:67:00:00:02" > "$G/functions/ncm.usb0/dev_addr" 2>/dev/null || true
  echo "02:f0:67:00:00:01" > "$G/functions/ncm.usb0/host_addr" 2>/dev/null || true
  ln -sf "$G/functions/ncm.usb0" "$G/configs/c.1/" || true
fi
echo "$UDC" > "$G/UDC" 2>/dev/null || true
EOF
chmod 0755 "$SSTAGE/usr/libexec/fugu-usb-gadget"

cat > "$SSTAGE/usr/lib/systemd/system/fugu-usb-gadget.service" << 'EOF'
[Unit]
Description=Nexus Player ConfigFS USB Serial & Ethernet Gadget
After=sys-kernel-config.mount
Before=network-pre.target serial-getty@ttyGS0.service

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/libexec/fugu-usb-gadget

[Install]
WantedBy=multi-user.target
EOF
chmod 0644 "$SSTAGE/usr/lib/systemd/system/fugu-usb-gadget.service"

cat > "$SSTAGE/usr/lib/systemd/system/fugu-bootguard-clear.service" << 'EOF'
[Unit]
Description=Clear Nexus Player U-Boot DRAM Watchdog Bootguard Flag
After=multi-user.target

[Service]
Type=oneshot
ExecStart=/usr/bin/dd if=/dev/zero of=/dev/mem bs=8 count=1 seek=33554400 conv=notrunc
RemainAfterExit=yes

[Install]
WantedBy=multi-user.target
EOF
chmod 0644 "$SSTAGE/usr/lib/systemd/system/fugu-bootguard-clear.service"

# 4. Hardware verification & showcase utilities
install -m 0755 "$ROOT_DIR/open-rogue-fw/xorg-driver-fugu/fugu-gui" "$SSTAGE/usr/local/bin/fugu-gui"
for bin in fugu_2d_bench fugu_kms_test fugu_wayland_demo fugu_x11_demo; do
  install -m 0755 "$USERSPACE_DIR/$bin" "$SSTAGE/usr/local/bin/$bin"
done

install -m 0644 "$FW_DIR/open-rogue-fw-1.72.4.12.ldr" \
  "$SSTAGE/usr/share/open-rogue-fw/open-rogue-fw-1.72.4.12.ldr"
install -m 0644 "$FW_DIR/rogue_1.72.4.12_v1.fw" \
  "$SSTAGE/usr/share/open-rogue-fw/rogue_1.72.4.12_v1.fw"
install -m 0644 "$FW_DIR/rogue_1.72.4.12_v1.fw" \
  "$SSTAGE/lib/firmware/powervr/rogue_1.72.4.12_v1.fw"

# 5. PowerVR G6430 Vulkan 1.2 ICD & Zink OpenGL 3.2 / OpenGL ES 3.1 defaults
if [ -f "$USERSPACE_DIR/libvulkan_powervr_mesa.so" ]; then
  install -m 0644 "$USERSPACE_DIR/libvulkan_powervr_mesa.so" \
    "$SSTAGE/usr/lib/x86_64-linux-gnu/fugu/libvulkan_powervr_mesa.so"
  cat > "$SSTAGE/usr/share/vulkan/icd.d/fugu_powervr_icd.x86_64.json" << 'EOF'
{
    "ICD": {
        "api_version": "1.2.370",
        "library_path": "/usr/lib/x86_64-linux-gnu/fugu/libvulkan_powervr_mesa.so"
    },
    "file_format_version": "1.0.1"
}
EOF
  chmod 0644 "$SSTAGE/usr/share/vulkan/icd.d/fugu_powervr_icd.x86_64.json"
  cat > "$SSTAGE/etc/environment.d/50-fugu-gpu.conf" << 'EOF'
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/fugu_powervr_icd.x86_64.json
MESA_LOADER_DRIVER_OVERRIDE=zink
EOF
  chmod 0644 "$SSTAGE/etc/environment.d/50-fugu-gpu.conf"
  cat > "$SSTAGE/etc/profile.d/fugu-gpu.sh" << 'EOF'
export VK_ICD_FILENAMES="${VK_ICD_FILENAMES:-/usr/share/vulkan/icd.d/fugu_powervr_icd.x86_64.json}"
export MESA_LOADER_DRIVER_OVERRIDE="${MESA_LOADER_DRIVER_OVERRIDE:-zink}"
EOF
  chmod 0644 "$SSTAGE/etc/profile.d/fugu-gpu.sh"
fi

cat > "$SSTAGE/DEBIAN/conffiles" << 'EOF'
/etc/asound.conf
/etc/apt/sources.list.d/nexus-player-linux.list
/etc/initramfs-tools/conf.d/fugu.conf
/etc/modprobe.d/fugu-alsa.conf
EOF

cat > "$SSTAGE/DEBIAN/postinst" << 'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
    # Clean up legacy unmanaged v2.0.x files if upgrading
    for old_unit in fugu-zram.service fugu-wifi-tuning.service; do
        systemctl disable --now "$old_unit" >/dev/null 2>&1 || true
        rm -f "/etc/systemd/system/$old_unit"
    done
    rm -f /etc/modules-load.d/fugu-rgx.conf /etc/modules-load.d/fugu-bt.conf \
          /etc/tmpfiles.d/fugu-reboot.conf /etc/tmpfiles.d/fugu-cpufreq.conf \
          /etc/systemd/system/fugu-usb-gadget.service \
          /etc/systemd/system/fugu-bootguard-clear.service \
          /usr/local/sbin/fugu-usb-gadget.sh /usr/local/sbin/fugu-wifi-keeper.sh

    systemctl daemon-reload >/dev/null 2>&1 || true
    systemctl enable fugu-usb-gadget.service fugu-bootguard-clear.service \
        serial-getty@ttyGS0.service >/dev/null 2>&1 || true
    systemd-tmpfiles --create /usr/lib/tmpfiles.d/fugu-hardware.conf >/dev/null 2>&1 || true

    LATEST_KVER="$(ls -1 /boot/vmlinuz-*-fugu 2>/dev/null | sed 's#^/boot/vmlinuz-##' | sort -V | tail -n 1 || true)"
    if [ -n "$LATEST_KVER" ] && command -v update-initramfs >/dev/null 2>&1; then
        if [ ! -f "/boot/initrd.img-${LATEST_KVER}" ]; then
            update-initramfs -c -k "$LATEST_KVER" || true
        else
            update-initramfs -u -k "$LATEST_KVER" || true
        fi
        /etc/kernel/postinst.d/zz-fugu-uboot "$LATEST_KVER" "/boot/vmlinuz-${LATEST_KVER}" || true
    fi
fi
exit 0
EOF
chmod 0755 "$SSTAGE/DEBIAN/postinst"

S_INSTALLED_KB="$(du -sk "$SSTAGE" | awk '{print $1}')"
cat > "$SSTAGE/DEBIAN/control" << EOF
Package: fugu-support
Version: ${SUPPORT_VER}
Section: admin
Priority: optional
Architecture: amd64
Installed-Size: ${S_INSTALLED_KB}
Depends: linux-image-fugu, xserver-xorg-video-fugu, initramfs-tools, zstd, systemd-zram-generator, iw
Recommends: alsa-utils, bluez, wpasupplicant, wireless-regdb, netplan.io, systemd-timesyncd, libdrm2, libvulkan1, libegl-mesa0, libgl1-mesa-dri, libgles2
Conflicts: fugu-graphics-audio (<< 2.0.0)
Replaces: fugu-graphics-audio (<< 2.0.0)
Provides: fugu-graphics-audio
Maintainer: Nexus Player Mainline Linux <fugu@localhost>
Description: Board support, PowerVR G6430 Vulkan/Zink & APT repo for Nexus Player
 Configures PowerVR G6430 Series 6 Vulkan 1.2 ICD & Zink OpenGL 3.2 / GLES 3.1
 acceleration, open-rogue-fw META2 firmware (/lib/firmware/powervr), Moorefield
 HAD v1 HDMI ALSA audio (/etc/asound.conf + card 0 index), native Ubuntu
 initramfs-tools + U-Boot kernel sync hooks, systemd-zram-generator, USB
 composite gadget (ttyGS0 + usb0), udev Wi-Fi power-save tuning, cpu schedutil
 + PCI reboot tmpfiles, U-Boot watchdog bootguard clear, the signed Nexus
 Player Ubuntu 26.04 APT repository, and 2D/3D hardware demo utilities.
EOF
find "$SSTAGE" -type d -exec chmod 0755 {} +
dpkg-deb -Zgzip --build --root-owner-group "$SSTAGE" \
  "$OUT_DIR/fugu-support_${SUPPORT_VER}_amd64.deb"

ls -lh "$OUT_DIR"/*.deb
