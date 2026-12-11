#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only OR MIT
# Build standard Ubuntu 26.04 LTS (resolute) .deb packages for Nexus Player (fugu):
#   1. linux-image-<krel>      (Ubuntu 7.0 kernel + in-tree modules + extra/fugu_rgx_drm.ko)
#   2. linux-image-fugu        (Kernel metapackage tracking the latest linux-image-<krel>)
#   3. xserver-xorg-video-fugu (Clean-room Xorg KMS/EXA 2D driver fugu_drv.so)
#   4. fugu-support            (Top-level board support: tools, ALSA/modprobe/APT configs)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
KDIR="${KDIR:?Must set KDIR to built Linux kernel source directory}"
KMOD_KO="${KMOD_KO:?Must set KMOD_KO to built fugu_rgx_drm.ko}"
USERSPACE_DIR="${USERSPACE_DIR:?Must set USERSPACE_DIR containing fugu_drv.so and fugu_* tools}"
FW_DIR="${FW_DIR:?Must set FW_DIR containing open-rogue-fw-1.72.4.12.ldr and rogue_1.72.4.12_v1.fw}"
UBUNTU_KVER="${UBUNTU_KVER:?Must set UBUNTU_KVER (e.g. 7.0.0-48.48)}"
PKG_REV="${PKG_REV:-1}"
SUPPORT_VER="${SUPPORT_VER:-2.0.0-1}"
OUT_DIR="${OUT_DIR:-$ROOT_DIR/dist}"
WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT

mkdir -p "$OUT_DIR"
KREL="$(cat "$KDIR/include/config/kernel.release")"
KPKG_VER="${UBUNTU_KVER}+fugu${PKG_REV}"

echo "=== [1/4] Packaging linux-image-${KREL} (${KPKG_VER}) ==="
KSTAGE="$WORK_DIR/linux-image-${KREL}"
mkdir -p "$KSTAGE/boot" "$KSTAGE/DEBIAN" "$KSTAGE/lib/modules/${KREL}/extra"

make -C "$KDIR" ARCH=x86_64 INSTALL_MOD_PATH="$KSTAGE" INSTALL_MOD_STRIP=1 modules_install
rm -f "$KSTAGE/lib/modules/${KREL}/build" "$KSTAGE/lib/modules/${KREL}/source"

install -m 0644 "$KDIR/arch/x86/boot/bzImage" "$KSTAGE/boot/vmlinuz-${KREL}"
install -m 0644 "$KDIR/System.map" "$KSTAGE/boot/System.map-${KREL}"
install -m 0644 "$KDIR/.config" "$KSTAGE/boot/config-${KREL}"

install -m 0644 "$KMOD_KO" "$KSTAGE/lib/modules/${KREL}/extra/fugu_rgx_drm.ko"
strip --strip-debug "$KSTAGE/lib/modules/${KREL}/extra/fugu_rgx_drm.ko"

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
 MIT/GPLv2 PowerVR G6430 Atomic KMS + 2D TLA + HAD v1 HDMI audio driver
 (fugu_rgx_drm.ko with embedded open-rogue-fw META2 firmware).
EOF

cat > "$KSTAGE/DEBIAN/postinst" << EOF
#!/bin/sh
set -e
if [ "\$1" = "configure" ]; then
    depmod -a "${KREL}" || true
    if [ -f /boot/vmlinuz ]; then
        cp -f /boot/vmlinuz /boot/vmlinuz.old || true
    fi
    cp -f "/boot/vmlinuz-${KREL}" /boot/vmlinuz.new
    sync
    mv -f /boot/vmlinuz.new /boot/vmlinuz
    sync
fi
exit 0
EOF

cat > "$KSTAGE/DEBIAN/postrm" << EOF
#!/bin/sh
set -e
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
 Linux 7.0 kernel image and PowerVR G6430 KMS/2D/HDMI-audio modules.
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
  "$SSTAGE/etc/modules-load.d" \
  "$SSTAGE/etc/apt/sources.list.d" \
  "$SSTAGE/usr/share/keyrings" \
  "$SSTAGE/usr/local/bin" \
  "$SSTAGE/usr/share/open-rogue-fw"

install -m 0644 "$ROOT_DIR/open-rogue-fw/xorg-driver-fugu/asound-fugu.conf" "$SSTAGE/etc/asound.conf"
printf "fugu_rgx_drm\n" > "$SSTAGE/etc/modules-load.d/fugu-rgx.conf"
chmod 0644 "$SSTAGE/etc/modules-load.d/fugu-rgx.conf"

install -m 0644 "$ROOT_DIR/apt/fugu-archive-keyring.gpg" \
  "$SSTAGE/usr/share/keyrings/fugu-archive-keyring.gpg"
cat > "$SSTAGE/etc/apt/sources.list.d/nexus-player-linux.list" << 'EOF'
deb [arch=amd64 signed-by=/usr/share/keyrings/fugu-archive-keyring.gpg] https://jay0lee.github.io/nexus-player-linux/apt resolute main
EOF
chmod 0644 "$SSTAGE/etc/apt/sources.list.d/nexus-player-linux.list"

install -m 0755 "$ROOT_DIR/open-rogue-fw/xorg-driver-fugu/fugu-gui" "$SSTAGE/usr/local/bin/fugu-gui"
for bin in fugu_2d_bench fugu_kms_test fugu_wayland_demo fugu_x11_demo; do
  install -m 0755 "$USERSPACE_DIR/$bin" "$SSTAGE/usr/local/bin/$bin"
done

install -m 0644 "$FW_DIR/open-rogue-fw-1.72.4.12.ldr" \
  "$SSTAGE/usr/share/open-rogue-fw/open-rogue-fw-1.72.4.12.ldr"
install -m 0644 "$FW_DIR/rogue_1.72.4.12_v1.fw" \
  "$SSTAGE/usr/share/open-rogue-fw/rogue_1.72.4.12_v1.fw"

cat > "$SSTAGE/DEBIAN/conffiles" << 'EOF'
/etc/asound.conf
/etc/modules-load.d/fugu-rgx.conf
/etc/apt/sources.list.d/nexus-player-linux.list
EOF

S_INSTALLED_KB="$(du -sk "$SSTAGE" | awk '{print $1}')"
cat > "$SSTAGE/DEBIAN/control" << EOF
Package: fugu-support
Version: ${SUPPORT_VER}
Section: admin
Priority: optional
Architecture: amd64
Installed-Size: ${S_INSTALLED_KB}
Depends: linux-image-fugu, xserver-xorg-video-fugu
Recommends: alsa-utils, libdrm2, libwayland-client0, libx11-6, labwc, foot, xwayland, openbox, xterm
Conflicts: fugu-graphics-audio (<< 2.0.0)
Replaces: fugu-graphics-audio (<< 2.0.0)
Provides: fugu-graphics-audio
Maintainer: Nexus Player Mainline Linux <fugu@localhost>
Description: Board support, GUI launcher & APT repo for ASUS/Google Nexus Player
 Configures default Moorefield HAD v1 HDMI ALSA audio (/etc/asound.conf),
 automatic PowerVR G6430 KMS/2D driver loading, the signed Nexus Player
 Ubuntu 26.04 APT repository, fugu-gui Wayland/X11 launcher, and the 1080p
 hardware verification and 60 FPS demo suite.
EOF
find "$SSTAGE" -type d -exec chmod 0755 {} +
dpkg-deb -Zgzip --build --root-owner-group "$SSTAGE" \
  "$OUT_DIR/fugu-support_${SUPPORT_VER}_amd64.deb"

ls -lh "$OUT_DIR"/*.deb
