#!/opt/homebrew/bin/bash
set -euo pipefail
export PATH="/opt/homebrew/opt/gnu-sed/libexec/gnubin:/opt/homebrew/opt/cpio/bin:/opt/homebrew/bin:$PATH"

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT_DIR/initramfs-work"
ROOT="$WORK/rootfs-ubuntu-initrd"
DUMP="$ROOT_DIR/device-dump"
APKD="$WORK/alpine-pkgs/root"

rm -rf "$ROOT"
mkdir -p "$ROOT"/{bin,sbin,usr/bin,usr/sbin,lib,usr/lib,lib/firmware/brcm,etc,proc,sys,dev,run,newroot}

cp "$WORK/busybox" "$ROOT/bin/busybox"
chmod 0755 "$ROOT/bin/busybox"
ln -sf busybox "$ROOT/bin/sh"

# Include e2fsck from Alpine musl for clean ext4 boot checks
cp -a "$APKD/lib/"* "$ROOT/lib/"
mkdir -p "$ROOT/lib64"
ln -sf ../lib/ld-musl-x86_64.so.1 "$ROOT/lib64/ld-linux-x86-64.so.2" 2>/dev/null || true
cp -a "$APKD/usr/lib/"lib{ext2fs,com_err,blkid,uuid,e2p,econf}* "$ROOT/usr/lib/"
cp -a "$APKD/sbin/e2fsck" "$ROOT/sbin/e2fsck" 2>/dev/null || true

# Bundle Broadcom BCM4354 Wi-Fi & Bluetooth firmware + wireless regulatory.db
# inside initramfs because built-in cfg80211/brcmfmac/hci_bcm probe before switch_root!
cp -a "$WORK/rootfs/lib/firmware/brcm/"* "$ROOT/lib/firmware/brcm/"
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
