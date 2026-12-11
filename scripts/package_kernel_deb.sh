#!/usr/bin/env bash
set -euo pipefail

export PATH="/opt/homebrew/opt/gnu-sed/libexec/gnubin:/opt/homebrew/opt/gawk/libexec/gnubin:/opt/homebrew/opt/make/libexec/gnubin:/opt/homebrew/opt/bison/bin:/opt/homebrew/opt/flex/bin:/opt/homebrew/opt/bc/bin:/opt/homebrew/opt/cpio/bin:/opt/homebrew/opt/openssl@3/bin:/opt/homebrew/bin:$PATH"

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
KDIR="$ROOT_DIR/build/linux-6.18.67"
KREL="$(cat "$KDIR/include/config/kernel.release")"
PKG_NAME="linux-image-${KREL}"
PKG_VER="6.18.67-2"
STAGE="$ROOT_DIR/build/deb-stage/${PKG_NAME}_${PKG_VER}_amd64"

echo "Staging Debian package ${PKG_NAME} (${PKG_VER}) for kernel release ${KREL}..."
rm -rf "$STAGE"
mkdir -p "$STAGE/boot" "$STAGE/DEBIAN"

cd "$KDIR"
make ARCH=x86_64 CROSS_COMPILE=x86_64-elf- SHELL=/opt/homebrew/bin/bash \
  INSTALL_MOD_PATH="$STAGE" INSTALL_MOD_STRIP=1 modules_install

# Remove host build/source symlinks pointing to macOS paths
rm -f "$STAGE/lib/modules/${KREL}/build" "$STAGE/lib/modules/${KREL}/source"

# Install kernel image, System.map, and config into /boot
cp -f "$KDIR/arch/x86/boot/bzImage" "$STAGE/boot/vmlinuz-${KREL}"
cp -f "$KDIR/System.map" "$STAGE/boot/System.map-${KREL}"
cp -f "$KDIR/.config" "$STAGE/boot/config-${KREL}"

INSTALLED_KB="$(du -sk "$STAGE" | awk '{print $1}')"

cat > "$STAGE/DEBIAN/control" << EOF
Package: ${PKG_NAME}
Version: ${PKG_VER}
Section: kernel
Priority: optional
Architecture: amd64
Installed-Size: ${INSTALLED_KB}
Maintainer: Nexus Player Mainline Linux <fugu@localhost>
Provides: linux-image, kvm-modules, wireguard-modules, fuse-module
Description: Mainline Linux ${KREL} LTS for ASUS/Google Nexus Player (fugu)
 Custom-configured mainline Linux 6.18.67 LTS x86_64 kernel and loadable
 modules for Intel Atom Z3560 (Moorefield) booting via U-Boot SFI -> ACPI.
 Includes Moorefield 500-1833 MHz intel_pstate scaling, coretemp die thermal
 monitoring, DWC3 Micro-USB composite gadget, Broadcom BCM4354 Wi-Fi/BT,
 modular ALSA sound (snd-pcm, snd-usb-audio), KVM-Intel, WireGuard,
 nftables/iptables, BNEP, FUSE, OverlayFS, and USB OTG.
EOF

cat > "$STAGE/DEBIAN/postinst" << EOF
#!/bin/sh
set -e
if [ "\$1" = "configure" ]; then
    depmod -a "${KREL}" || true
    cp -f "/boot/vmlinuz-${KREL}" /boot/vmlinuz.new
    sync
    mv -f /boot/vmlinuz.new /boot/vmlinuz
    sync
fi
exit 0
EOF
chmod 0755 "$STAGE/DEBIAN/postinst"

# Archive staging tree with root:root ownership so dpkg-deb on the Nexus Player builds a clean .deb
TAR_OUT="$ROOT_DIR/build/deb-stage/${PKG_NAME}_${PKG_VER}_amd64.tar.gz"
COPYFILE_DISABLE=1 tar --no-xattrs -C "$ROOT_DIR/build/deb-stage" --uid 0 --gid 0 -czf "$TAR_OUT" "${PKG_NAME}_${PKG_VER}_amd64"
ls -lh "$TAR_OUT"
