#!/usr/bin/env bash
set -euo pipefail
export PATH="/opt/homebrew/opt/gnu-sed/libexec/gnubin:/opt/homebrew/opt/cpio/bin:/opt/homebrew/bin:$PATH"

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT_DIR/initramfs-work"
ROOT="$WORK/rootfs-ubuntu-initrd"
APKD="$WORK/alpine-pkgs/root"
BRCM_DIR="${BRCM_DIR:-$ROOT_DIR/brcm-firmware}"

mkdir -p "$WORK" "$APKD"

# Auto-fetch Alpine x86_64 busybox-static + e2fsck on a fresh clone if not cached
if [ ! -x "$WORK/busybox" ] || [ ! -x "$APKD/sbin/e2fsck" ]; then
  echo "Fetching Alpine Linux x86_64 busybox-static and e2fsprogs into $WORK..."
  ALPINE_REPO="https://dl-cdn.alpinelinux.org/alpine/latest-stable/main/x86_64"
  TMP_APK="$WORK/alpine-apk-cache"
  mkdir -p "$TMP_APK"
  curl -fsSL "$ALPINE_REPO/APKINDEX.tar.gz" -o "$TMP_APK/APKINDEX.tar.gz"
  tar -xzf "$TMP_APK/APKINDEX.tar.gz" -C "$TMP_APK" APKINDEX

  for pkg in busybox-static musl e2fsprogs e2fsprogs-libs libblkid libuuid libeconf; do
    VER=$(awk -v p="$pkg" '
      $0 == "P:" p { found=1; next }
      found && /^V:/ { sub(/^V:/, ""); print; exit }
      /^$/ { found=0 }
    ' "$TMP_APK/APKINDEX")
    if [ -z "$VER" ]; then
      echo "Note: Alpine package $pkg not found in index, skipping."
      continue
    fi
    APK_FILE="${pkg}-${VER}.apk"
    if [ ! -f "$TMP_APK/$APK_FILE" ]; then
      curl -fsSL "$ALPINE_REPO/$APK_FILE" -o "$TMP_APK/$APK_FILE"
    fi
    tar -xzf "$TMP_APK/$APK_FILE" -C "$APKD" 2>/dev/null || true
  done

  if [ -x "$APKD/bin/busybox.static" ]; then
    cp "$APKD/bin/busybox.static" "$WORK/busybox"
    chmod 0755 "$WORK/busybox"
  fi
fi

rm -rf "$ROOT"
mkdir -p "$ROOT"/{bin,sbin,usr/bin,usr/sbin,lib,usr/lib,lib/firmware/brcm,etc,proc,sys,dev,run,newroot}

cp "$WORK/busybox" "$ROOT/bin/busybox"
chmod 0755 "$ROOT/bin/busybox"
ln -sf busybox "$ROOT/bin/sh"

# Include e2fsck from Alpine musl for clean ext4 boot checks
cp -a "$APKD/lib/"* "$ROOT/lib/" 2>/dev/null || true
mkdir -p "$ROOT/lib64"
ln -sf ../lib/ld-musl-x86_64.so.1 "$ROOT/lib64/ld-linux-x86-64.so.2" 2>/dev/null || true
cp -a "$APKD/usr/lib/"lib{ext2fs,com_err,blkid,uuid,e2p,econf}* "$ROOT/usr/lib/" 2>/dev/null || true
cp -a "$APKD/sbin/e2fsck" "$ROOT/sbin/e2fsck" 2>/dev/null || true

# Bundle user-extracted Broadcom BCM4354 Wi-Fi & Bluetooth firmware if present
# (built-in cfg80211/brcmfmac/hci_bcm probe before switch_root).
# If absent, builds a 100% open-source blob-free initrd; firmware can be appended
# later with scripts/append_brcm_firmware.sh.
if [ -d "$BRCM_DIR" ] && [ -n "$(ls -A "$BRCM_DIR" 2>/dev/null)" ]; then
  cp -a "$BRCM_DIR/"* "$ROOT/lib/firmware/brcm/"
elif [ -d "$WORK/rootfs/lib/firmware/brcm" ] && [ -n "$(ls -A "$WORK/rootfs/lib/firmware/brcm" 2>/dev/null)" ]; then
  cp -a "$WORK/rootfs/lib/firmware/brcm/"* "$ROOT/lib/firmware/brcm/"
else
  echo "Note: No Broadcom firmware in $BRCM_DIR; building blob-free initrd."
fi
cp -a "$WORK/rootfs/lib/firmware/regulatory.db"* "$ROOT/lib/firmware/" 2>/dev/null || true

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

if [ -x /sbin/e2fsck ]; then
  /sbin/e2fsck -p "$ROOTDEV" >/dev/kmsg 2>&1 || true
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

cd "$ROOT"
find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "$WORK/initrd-ubuntu-fugu.cpio.gz"
ls -lh "$WORK/initrd-ubuntu-fugu.cpio.gz"
