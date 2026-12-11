#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only OR MIT
# Build the compact (<2 MiB) Ubuntu busybox-static bootstrap/fallback initrd
# embedded inside mmcblk0p1 (fugu-uboot-standalone-oss.img).
#
# Once Ubuntu 26.04 LTS is installed on mmcblk0p11, /boot/initrd.img on the
# ext4 rootfs is generated and maintained natively by Ubuntu's standard
# initramfs-tools (update-initramfs).
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${WORK:-$ROOT_DIR/initramfs-work}"
ROOT="$WORK/rootfs-ubuntu-initrd"
BRCM_DIR="${BRCM_DIR:-$ROOT_DIR/brcm-firmware}"

mkdir -p "$WORK"

# Locate or fetch Ubuntu's official amd64 busybox-static binary
if [ ! -x "$WORK/busybox" ]; then
  if [ "$(uname -s)-$(uname -m)" = "Linux-x86_64" ] && [ -x /bin/busybox ] && ! ldd /bin/busybox >/dev/null 2>&1; then
    cp /bin/busybox "$WORK/busybox"
    chmod 0755 "$WORK/busybox"
  else
    echo "Fetching official Ubuntu amd64 busybox-static package..."
    TMP_DEB="$(mktemp -d)"
    UBU_POOL="http://archive.ubuntu.com/ubuntu/pool/main/b/busybox"
    DEB_NAME="$(curl -fsSL "$UBU_POOL/" | sed -n 's/.*href="\(busybox-static_[^"]*_amd64\.deb\)".*/\1/p' | sort -V | tail -n 1)"
    if [ -z "$DEB_NAME" ]; then
      echo "ERROR: Could not locate busybox-static_amd64.deb in Ubuntu archive" >&2
      rm -rf "$TMP_DEB"
      exit 1
    fi
    curl -fsSL "$UBU_POOL/$DEB_NAME" -o "$TMP_DEB/busybox-static.deb"
    (cd "$TMP_DEB" && ar x busybox-static.deb && tar -xf data.tar.*)
    cp "$TMP_DEB"/bin/busybox "$WORK/busybox" 2>/dev/null || cp "$TMP_DEB"/usr/bin/busybox "$WORK/busybox"
    chmod 0755 "$WORK/busybox"
    rm -rf "$TMP_DEB"
  fi
fi

rm -rf "$ROOT"
mkdir -p "$ROOT"/{bin,sbin,usr/bin,usr/sbin,lib/firmware/brcm,etc,proc,sys,dev,run,newroot}

cp "$WORK/busybox" "$ROOT/bin/busybox"
chmod 0755 "$ROOT/bin/busybox"
ln -sf busybox "$ROOT/bin/sh"

if [ -d "$BRCM_DIR" ] && [ -n "$(ls -A "$BRCM_DIR" 2>/dev/null)" ]; then
  cp -a "$BRCM_DIR/"* "$ROOT/lib/firmware/brcm/"
else
  echo "Note: No Broadcom firmware in $BRCM_DIR; building blob-free fallback initrd."
fi

cat > "$ROOT/init" << 'EOF'
#!/bin/busybox sh
/bin/busybox --install -s /bin

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev

ROOTDEV="/dev/mmcblk0p11"
for arg in $(cat /proc/cmdline); do
  case "$arg" in
    root=*) ROOTDEV="${arg#root=}" ;;
  esac
done

echo "[fugu-initrd] Waiting for root filesystem ($ROOTDEV)..." > /dev/kmsg
i=0
while [ ! -b "$ROOTDEV" ] && [ "$i" -lt 150 ]; do
  usleep 100000
  i=$((i + 1))
done

if [ ! -b "$ROOTDEV" ]; then
  echo "[fugu-initrd] ERROR: $ROOTDEV did not appear! Dropping to rescue shell." > /dev/tty0
  exec /bin/sh </dev/tty0 >/dev/tty0 2>&1
fi

mount -t ext4 -o rw,noatime "$ROOTDEV" /newroot
if [ -x /newroot/sbin/init ] || [ -L /newroot/sbin/init ]; then
  echo "[fugu-initrd] Switching root to Ubuntu on $ROOTDEV..." > /dev/kmsg
  mount --move /dev /newroot/dev 2>/dev/null || true
  umount /proc /sys 2>/dev/null || true
  exec switch_root /newroot /sbin/init
fi

echo "[fugu-initrd] ERROR: /sbin/init missing on $ROOTDEV! Dropping to rescue shell." > /dev/tty0
exec /bin/sh </dev/tty0 >/dev/tty0 2>&1
EOF
chmod 0755 "$ROOT/init"

(cd "$ROOT" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "$WORK/initrd-ubuntu-fugu.cpio.gz")
ls -lh "$WORK/initrd-ubuntu-fugu.cpio.gz"
