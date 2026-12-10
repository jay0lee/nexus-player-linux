#!/opt/homebrew/bin/bash
set -euo pipefail
export PATH="/opt/homebrew/opt/gnu-sed/libexec/gnubin:/opt/homebrew/opt/cpio/bin:/opt/homebrew/opt/e2fsprogs/sbin:/opt/homebrew/bin:$PATH"

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT_DIR/initramfs-work"

# 1. Build 64 MiB ext4 staging payload for mmcblk0p9 (cache)
PAYLOAD_DIR="$WORK/installer-payload-dir"
PAYLOAD_IMG="$ROOT_DIR/fugu-installer-payload.ext4"
rm -rf "$PAYLOAD_DIR" "$PAYLOAD_IMG"
mkdir -p "$PAYLOAD_DIR"

cp "$ROOT_DIR/ubuntu-rootfs/ubuntu-base-26.04-base-amd64.tar.gz" "$PAYLOAD_DIR/ubuntu-base.tar.gz"
cp "$ROOT_DIR/build/linux-6.18.67/arch/x86/boot/bzImage" "$PAYLOAD_DIR/vmlinuz"
cp "$WORK/initrd-ubuntu-fugu.cpio.gz" "$PAYLOAD_DIR/initrd.img"
cp "$ROOT_DIR/scripts/ondevice_install_ubuntu.sh" "$PAYLOAD_DIR/ondevice_install_ubuntu.sh"
chmod 0755 "$PAYLOAD_DIR/ondevice_install_ubuntu.sh"

dd if=/dev/zero of="$PAYLOAD_IMG" bs=1048576 count=64 2>/dev/null
/opt/homebrew/opt/e2fsprogs/sbin/mke2fs -F -t ext4 -L fugu-stage -O ^metadata_csum_seed,^orphan_file -d "$PAYLOAD_DIR" "$PAYLOAD_IMG"
ls -lh "$PAYLOAD_IMG"

# 2. Build self-running RAM installer initramfs (reusing rootfs from build_initramfs.sh)
INST_ROOT="$WORK/rootfs-installer"
rm -rf "$INST_ROOT"
cp -a "$WORK/rootfs" "$INST_ROOT"
mkdir -p "$INST_ROOT/usr/share"
cp "$ROOT_DIR/scripts/ondevice_install_ubuntu.sh" "$INST_ROOT/usr/share/ondevice_install_ubuntu.sh"
chmod 0755 "$INST_ROOT/usr/share/ondevice_install_ubuntu.sh"

cat > "$INST_ROOT/init" << 'EOF'
#!/bin/busybox sh
/bin/busybox --install -s /bin

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mkdir -p /dev/pts /dev/shm /sys/kernel/config /tmp /run /mnt/cache /mnt/ubuntu
mount -t devpts devpts /dev/pts
mount -t tmpfs tmpfs /tmp
mount -t tmpfs tmpfs /run
mount -t configfs configfs /sys/kernel/config 2>/dev/null || true

hostname fugu-installer
echo 4 > /proc/sys/kernel/printk
ip link set lo up 2>/dev/null || true

log() {
  echo "$*" > /dev/tty0 2>/dev/null || echo "$*"
}

log "========================================================================"
log " [FUGU] UBUNTU 26.04 LTS (x86_64) AUTOMATED eMMC INSTALLER"
log "========================================================================"

sleep 2

# Connect wlan0 to open "${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}" Wi-Fi for native apt-get package installation
log "[1/3] Connecting Broadcom BCM4354 Wi-Fi (wlan0) to '${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}'..."
i=0
while ! ip link show wlan0 >/dev/null 2>&1 && [ "$i" -lt 50 ]; do
  usleep 100000
  i=$((i + 1))
done

ip link set wlan0 up
/usr/sbin/iw dev wlan0 set power_save off 2>/dev/null || true

CONNECTED=0
for attempt in 1 2 3 4 5; do
  /usr/sbin/iw dev wlan0 connect "${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}" 2>/dev/null || true
  sleep 2
  if udhcpc -i wlan0 -t 5 -T 2 -n -q -s /usr/share/udhcpc/default.script 2>/dev/null; then
    CONNECTED=1
    break
  fi
  log "Retrying Wi-Fi association/DHCP (attempt $attempt)..."
done

WLAN_IP=$(ip -4 addr show wlan0 2>/dev/null | awk '/inet / {print $2}')
log "Wi-Fi wlan0 IP: ${WLAN_IP:-NONE}"
if [ "$CONNECTED" -ne 1 ] || [ -z "$WLAN_IP" ]; then
  log "ERROR: Could not obtain DHCP IP on '${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}'! Dropping to rescue shell."
  exec /bin/sh </dev/tty0 >/dev/tty0 2>&1
fi

log "[2/3] Mounting installer staging partition (/dev/mmcblk0p9)..."
/sbin/e2fsck -p /dev/mmcblk0p9 >/dev/tty0 2>&1 || true
if ! mount -t ext4 -o rw /dev/mmcblk0p9 /mnt/cache 2>/dev/tty0; then
  log "rw mount failed; retrying with -o ro,noload..."
  mount -t ext4 -o ro,noload /dev/mmcblk0p9 /mnt/cache 2>/dev/tty0 || true
fi
ls -lh /mnt/cache > /dev/tty0 2>&1 || true

log "[3/3] Installing Ubuntu 26.04 LTS onto /dev/mmcblk0p11 (userdata)..."
if /bin/sh /usr/share/ondevice_install_ubuntu.sh /mnt/cache; then
  umount /mnt/cache 2>/dev/null || true
  sync
  log "========================================================================"
  log " [SUCCESS] UBUNTU 26.04 LTS INSTALLED! Rebooting into eMMC in 5s..."
  log "========================================================================"
  sleep 5
  reboot -f
else
  log "ERROR: Installer exited with an error! Dropping to rescue shell on tty0."
  exec /bin/sh </dev/tty0 >/dev/tty0 2>&1
fi
EOF
chmod 0755 "$INST_ROOT/init"

(cd "$INST_ROOT" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "$WORK/initrd-fugu-installer.cpio.gz")

python3 "$ROOT_DIR/scripts/mkbootimg_fugu.py" \
  --kernel "$ROOT_DIR/build/linux-6.18.67/arch/x86/boot/bzImage" \
  --ramdisk "$WORK/initrd-fugu-installer.cpio.gz" \
  --second "$ROOT_DIR/build/u-boot/u-boot.bin" \
  -o "$ROOT_DIR/fugu-ubuntu-installer-boot.img"

python3 "$ROOT_DIR/scripts/mkbootimg_fugu.py" \
  --kernel "$ROOT_DIR/build/linux-6.18.67/arch/x86/boot/bzImage" \
  --ramdisk "$WORK/initrd-ubuntu-fugu.cpio.gz" \
  --second "$ROOT_DIR/build/u-boot/u-boot.bin" \
  --cmdline "fugu_bootmode=emmc" \
  -o "$ROOT_DIR/fugu-uboot-standalone.img"

ls -lh "$PAYLOAD_IMG" "$ROOT_DIR/fugu-ubuntu-installer-boot.img" "$ROOT_DIR/fugu-uboot-standalone.img"
