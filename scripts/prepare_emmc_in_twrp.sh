#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only OR MIT
# All-in-one Nexus Player (fugu) TWRP backup, firmware extraction, and Ubuntu 26.04 LTS installer.
#
# While booted in TWRP (fastboot boot twrp-3.4.0-0-fugu.img), this script:
#   1. Backs up your stock partitions to ./backups/ (unless already backed up or SKIP_BACKUP=1)
#   2. Extracts your device's Broadcom Wi-Fi/BT NVRAM & patch to ./brcm-firmware/ (+ mainline firmware)
#   3. Downloads & SHA-256-verifies the latest GitHub-attested bootstrap images (unless ./dist/ is populated)
#      and official Ubuntu 26.04 LTS base rootfs tarball
#   4. Formats mmcblk0p11, stages hands-free first-boot Ubuntu setup, flashes mmcblk0p1, and reboots
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
DIST_DIR="${DIST_DIR:-$ROOT_DIR/dist}"
BACKUP_DIR="${BACKUP_DIR:-$ROOT_DIR/backups}"
BRCM_DIR="${BRCM_DIR:-$ROOT_DIR/brcm-firmware}"
UBUNTU_TARBALL="${UBUNTU_TARBALL:-$ROOT_DIR/ubuntu-base-26.04-base-amd64.tar.gz}"
SKIP_BACKUP="${SKIP_BACKUP:-0}"

sha256_check() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum -c -
  else
    shasum -a 256 -c -
  fi
}

echo "=== [1/6] Waiting for TWRP ADB connection ==="
adb wait-for-recovery
# Wait for TWRP's initial MTP/ADB USB gadget re-enumeration to settle (up to 35s if /data has many files)
for _ in $(seq 1 35); do
  if adb shell "grep -q 'MTP Enabled' /tmp/recovery.log 2>/dev/null" 2>/dev/null; then
    sleep 2
    break
  fi
  sleep 1
done
adb wait-for-recovery

if [ "$SKIP_BACKUP" != "1" ] && [ ! -s "$BACKUP_DIR/mmcblk0_gpt_1m.bin" ]; then
  echo "=== [2/6] Backing up critical stock partitions to $BACKUP_DIR ==="
  mkdir -p "$BACKUP_DIR"
  for p in boot:mmcblk0p1 recovery:mmcblk0p2 fastboot:mmcblk0p3 factory:mmcblk0p4 \
           splashscreen:mmcblk0p5 panic:mmcblk0p6 misc:mmcblk0p7 temp:mmcblk0p8; do
    name="${p%%:*}"; dev="${p##*:}"
    echo "  -> Backing up $name ($dev)..."
    adb shell "dd if=/dev/block/$dev bs=1048576 2>/dev/null" > "$BACKUP_DIR/${name}.img"
  done
  adb shell "dd if=/dev/block/mmcblk0boot0 bs=1048576 2>/dev/null" > "$BACKUP_DIR/mmcblk0boot0.img"
  adb shell "dd if=/dev/block/mmcblk0boot1 bs=1048576 2>/dev/null" > "$BACKUP_DIR/mmcblk0boot1.img"
  adb shell "dd if=/dev/block/mmcblk0 bs=1048576 count=1 2>/dev/null" > "$BACKUP_DIR/mmcblk0_gpt_1m.bin"
else
  echo "=== [2/6] Existing backup found in $BACKUP_DIR (or SKIP_BACKUP=1); keeping safe ==="
fi

echo "=== [3/6] Preparing Broadcom BCM4354 Wi-Fi & Bluetooth firmware ($BRCM_DIR) ==="
mkdir -p "$BRCM_DIR"
adb shell "mkdir -p /mnt/sys /mnt/fac && mount -o ro /dev/block/mmcblk0p10 /mnt/sys 2>/dev/null || true; mount -o ro /dev/block/mmcblk0p4 /mnt/fac 2>/dev/null || true"
if [ ! -s "$BRCM_DIR/bcmdhd.cal" ] && [ ! -s "$BRCM_DIR/brcmfmac4354-sdio.txt" ]; then
  adb pull /mnt/sys/etc/wifi/bcmdhd.cal "$BRCM_DIR/bcmdhd.cal" || true
fi
if [ ! -s "$BRCM_DIR/BCM4350C0.hcd" ] && [ ! -s "$BRCM_DIR/BCM.hcd" ]; then
  adb pull /mnt/sys/vendor/firmware/BCM4350C0.hcd "$BRCM_DIR/BCM4350C0.hcd" || true
fi
if [ ! -s "$BRCM_DIR/mac.txt" ]; then
  adb pull /mnt/fac/wifi/mac.txt "$BRCM_DIR/mac.txt" 2>/dev/null || true
fi
adb shell "umount /mnt/sys /mnt/fac 2>/dev/null || true"

if [ ! -s "$BRCM_DIR/brcmfmac4354-sdio.bin" ]; then
  curl -fsSL "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/cypress/cyfmac4354-sdio.bin" \
    -o "$BRCM_DIR/brcmfmac4354-sdio.bin"
fi
if [ ! -s "$BRCM_DIR/brcmfmac4354-sdio.clm_blob" ]; then
  curl -fsSL "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/cypress/cyfmac4354-sdio.clm_blob" \
    -o "$BRCM_DIR/brcmfmac4354-sdio.clm_blob"
fi

echo "=== [4/6] Checking bootstrap images ($DIST_DIR) & Ubuntu 26.04 base tarball ==="
mkdir -p "$DIST_DIR"
STANDALONE_IMG="$DIST_DIR/fugu-uboot-standalone-oss.img"
[ -f "$DIST_DIR/fugu-uboot-standalone.img" ] && STANDALONE_IMG="$DIST_DIR/fugu-uboot-standalone.img"

BASE_INITRD="$DIST_DIR/initrd-ubuntu-fugu-oss.cpio.gz"
[ -f "$DIST_DIR/initrd-ubuntu-fugu.cpio.gz" ] && BASE_INITRD="$DIST_DIR/initrd-ubuntu-fugu.cpio.gz"

VMLINUZ="$DIST_DIR/vmlinuz-fugu"
if [ ! -f "$VMLINUZ" ]; then
  VMLINUZ="$(ls -1 "$DIST_DIR"/vmlinuz-*-fugu 2>/dev/null | sort -V | tail -n 1 || true)"
fi

if [ ! -f "$STANDALONE_IMG" ] || [ ! -f "$BASE_INITRD" ] || [ -z "${VMLINUZ:-}" ] || [ ! -f "$VMLINUZ" ]; then
  echo "  -> Downloading latest GitHub-attested bootstrap images..."
  BASE_URL="https://github.com/jay0lee/nexus-player-linux/releases/latest/download"
  for f in fugu-uboot-standalone-oss.img initrd-ubuntu-fugu-oss.cpio.gz SHA256SUMS.txt; do
    curl -fsSL "$BASE_URL/$f" -o "$DIST_DIR/$f"
  done
  VMLINUZ_NAME="$(awk '/vmlinuz-.*-fugu$/ {print $2}' "$DIST_DIR/SHA256SUMS.txt" | head -n 1)"
  curl -fsSL "$BASE_URL/$VMLINUZ_NAME" -o "$DIST_DIR/$VMLINUZ_NAME"
  (cd "$DIST_DIR" && grep -E "standalone-oss|initrd-ubuntu|vmlinuz-" SHA256SUMS.txt | sha256_check)
  STANDALONE_IMG="$DIST_DIR/fugu-uboot-standalone-oss.img"
  BASE_INITRD="$DIST_DIR/initrd-ubuntu-fugu-oss.cpio.gz"
  VMLINUZ="$DIST_DIR/$VMLINUZ_NAME"
fi

if [ ! -s "$UBUNTU_TARBALL" ]; then
  echo "  -> Downloading official Ubuntu 26.04 LTS (resolute) amd64 base rootfs..."
  curl -fL "https://cdimage.ubuntu.com/ubuntu-base/releases/26.04/release/ubuntu-base-26.04-base-amd64.tar.gz" \
    -o "$UBUNTU_TARBALL"
fi

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

FINAL_INITRD="$TMPDIR/initrd.img"
if [ -n "$(ls -A "$BRCM_DIR" 2>/dev/null)" ]; then
  "$ROOT_DIR/scripts/append_brcm_firmware.sh" "$BASE_INITRD" "$BRCM_DIR" "$FINAL_INITRD"
else
  cp "$BASE_INITRD" "$FINAL_INITRD"
fi

echo "=== [5/6] Formatting /dev/block/mmcblk0p11 (5.8 GiB ext4) and staging Ubuntu 26.04 ==="
mkdir -p "$TMPDIR/initrd-extract"
(cd "$TMPDIR/initrd-extract" && gzip -dc "$BASE_INITRD" | cpio -idmu bin/busybox 2>/dev/null)

adb push "$UBUNTU_TARBALL" /tmp/ubuntu-base.tar.gz
adb push "$VMLINUZ" /tmp/vmlinuz
adb push "$FINAL_INITRD" /tmp/initrd.img
adb push "$TMPDIR/initrd-extract/bin/busybox" /tmp/busybox
adb push "$ROOT_DIR/apt/fugu-archive-keyring.gpg" /tmp/fugu-archive-keyring.gpg
adb push "$STANDALONE_IMG" /tmp/fugu-uboot-standalone.img

OUT="$(adb shell '
set -e
# Disable TWRP MTP first so recovery releases its file handles on /data (/dev/block/mmcblk0p11)
twrp set tw_mtp_enabled 0 >/dev/null 2>&1 || true
umount /sdcard /data /mnt/ubuntu 2>/dev/null || umount -l /sdcard /data /mnt/ubuntu 2>/dev/null || true
sleep 1
mke2fs -F -t ext4 -L ubuntu-fugu -O ^metadata_csum_seed,^orphan_file /dev/block/mmcblk0p11 \
  || mke2fs -F -t ext4 -L ubuntu-fugu /dev/block/mmcblk0p11
mkdir -p /mnt/ubuntu
mount -t ext4 /dev/block/mmcblk0p11 /mnt/ubuntu
tar -xzpf /tmp/ubuntu-base.tar.gz -C /mnt/ubuntu
mkdir -p /mnt/ubuntu/boot /mnt/ubuntu/root/local-debs /mnt/ubuntu/lib/firmware/brcm \
         /mnt/ubuntu/usr/local/bin /mnt/ubuntu/usr/local/sbin \
         /mnt/ubuntu/usr/share/keyrings /mnt/ubuntu/etc/apt/sources.list.d
cp /tmp/vmlinuz /mnt/ubuntu/boot/vmlinuz
cp /tmp/initrd.img /mnt/ubuntu/boot/initrd.img
cp /tmp/busybox /mnt/ubuntu/usr/local/bin/busybox
chmod 0755 /mnt/ubuntu/usr/local/bin/busybox
for applet in ip ping ifconfig route udhcpc ntpd hwclock wget; do
  ln -sf /usr/local/bin/busybox "/mnt/ubuntu/usr/local/sbin/$applet"
done
cp /tmp/fugu-archive-keyring.gpg /mnt/ubuntu/usr/share/keyrings/fugu-archive-keyring.gpg
chmod 0644 /mnt/ubuntu/usr/share/keyrings/fugu-archive-keyring.gpg
echo "deb [arch=amd64 signed-by=/usr/share/keyrings/fugu-archive-keyring.gpg] https://jay0lee.github.io/nexus-player-linux/apt resolute main" \
  > /mnt/ubuntu/etc/apt/sources.list.d/nexus-player-linux.list
echo FUGU_PREP_STEP5_OK
')"
printf "%s\n" "$OUT"
if ! printf "%s\n" "$OUT" | grep -q "FUGU_PREP_STEP5_OK"; then
  echo "ERROR: Failed to format/mount /dev/block/mmcblk0p11 in TWRP!" >&2
  exit 1
fi

for deb in "$DIST_DIR"/*.deb; do
  [ -f "$deb" ] && adb push "$deb" /mnt/ubuntu/root/local-debs/ || true
done

if [ -n "$(ls -A "$BRCM_DIR" 2>/dev/null)" ]; then
  adb push "$BRCM_DIR"/. /mnt/ubuntu/lib/firmware/brcm/
fi

HOST_DNS="$({
  resolvectl dns 2>/dev/null | tr ' ' '\n'
  scutil --dns 2>/dev/null | awk '/nameserver\[[0-9]+\]/{print $3}'
  awk '/^nameserver/{print $2}' /etc/resolv.conf 2>/dev/null
} | grep -E '^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$' | grep -vE '^127\.' | head -n 1 || true)"
: "${HOST_DNS:=1.1.1.1}"
echo "Detected upstream IPv4 DNS for USB NAT: $HOST_DNS"

cat > "$TMPDIR/firstboot-init" << 'EOF'
#!/bin/sh
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mkdir -p /dev/pts /dev/shm /run /tmp /sys/kernel/config
mount -t devpts devpts /dev/pts
mount -t tmpfs tmpfs /run
mount -t tmpfs tmpfs /tmp
mount -t configfs configfs /sys/kernel/config 2>/dev/null || true

hostname fugu
ip link set lo up 2>/dev/null || true
# Clear U-Boot DRAM bootguard flag now that first-boot init is up
dd if=/dev/zero of=/dev/mem bs=8 count=1 seek=33554400 conv=notrunc 2>/dev/null || true

# Bring up Micro-USB Composite Gadget (CDC ACM serial ttyGS0 + CDC NCM Ethernet usb0)
UDC=$(ls /sys/class/udc 2>/dev/null | head -n 1)
if [ -n "$UDC" ]; then
  G=/sys/kernel/config/usb_gadget/fugu
  mkdir -p "$G/strings/0x409" "$G/configs/c.1/strings/0x409" "$G/functions/acm.usb0" "$G/functions/ncm.usb0"
  echo 0x1d6b > "$G/idVendor"
  echo 0x0104 > "$G/idProduct"
  echo 0x0100 > "$G/bcdDevice"
  echo 0x0200 > "$G/bcdUSB"
  echo 0xEF   > "$G/bDeviceClass"
  echo 0x02   > "$G/bDeviceSubClass"
  echo 0x01   > "$G/bDeviceProtocol"
  echo "FUGU0001"             > "$G/strings/0x409/serialnumber"
  echo "ASUS/Google"          > "$G/strings/0x409/manufacturer"
  echo "Nexus Player Ubuntu"  > "$G/strings/0x409/product"
  echo "CDC ACM Serial + NCM" > "$G/configs/c.1/strings/0x409/configuration"
  echo 500                    > "$G/configs/c.1/MaxPower"
  echo "02:f0:67:00:00:01"    > "$G/functions/ncm.usb0/host_addr"
  echo "02:f0:67:00:00:02"    > "$G/functions/ncm.usb0/dev_addr"
  ln -sf "$G/functions/acm.usb0" "$G/configs/c.1/"
  ln -sf "$G/functions/ncm.usb0" "$G/configs/c.1/"
  echo "$UDC" > "$G/UDC"
  sleep 1
  ip link set usb0 up 2>/dev/null || true
  ip addr add 169.254.77.2/16 dev usb0 2>/dev/null || true
  ip addr add 10.77.0.2/24 dev usb0 2>/dev/null || true
  ip addr add 192.168.2.2/24 dev usb0 2>/dev/null || true
  ip route add default via 10.77.0.1 dev usb0 2>/dev/null || true
fi

rm -f /etc/resolv.conf
cat > /etc/resolv.conf << 'DNS'
nameserver __HOST_DNS__
nameserver 1.1.1.1
nameserver 8.8.8.8
DNS

msg() {
  echo "$*" > /dev/tty0 2>/dev/null || true
  [ -c /dev/ttyGS0 ] && echo "$*" > /dev/ttyGS0 2>/dev/null || true
}

msg ""
msg "========================================================================"
msg " Nexus Player (fugu) Ubuntu 26.04 LTS — Automatic First-Boot Setup"
msg " Waiting for USB internet sharing from your host computer..."
msg "   Linux host: 10.77.0.1/24 NAT   |   macOS Internet Sharing: 192.168.2.1"
msg "========================================================================"

# Automatically detect USB internet (Linux 10.77.0.1 or macOS 192.168.2.1) and complete install hands-free
ACTIVE_GW="10.77.0.1"
while true; do
  if ping -c 1 -W 1 10.77.0.1 >/dev/null 2>&1; then
    ACTIVE_GW="10.77.0.1"
    ip route replace default via 10.77.0.1 dev usb0 2>/dev/null || true
  elif ping -c 1 -W 1 192.168.2.1 >/dev/null 2>&1; then
    ACTIVE_GW="192.168.2.1"
    ip route replace default via 192.168.2.1 dev usb0 2>/dev/null || true
    grep -q "192.168.2.1" /etc/resolv.conf 2>/dev/null || {
      printf "nameserver 192.168.2.1\nnameserver __HOST_DNS__\nnameserver 1.1.1.1\n" > /etc/resolv.conf
    }
  fi

  if ping -c 1 -W 2 1.1.1.1 >/dev/null 2>&1; then
    msg "[FUGU] Internet detected via $ACTIVE_GW! Starting automated Ubuntu 26.04 setup..."
    rm -f /tmp/finish.rc
    if [ -c /dev/ttyGS0 ]; then
      (USB_GW="$ACTIVE_GW" /usr/local/sbin/fugu-finish-install </dev/null; echo $? > /tmp/finish.rc) 2>&1 \
        | tee /tmp/firstboot.log /dev/tty0 /dev/ttyGS0 >/dev/null || true
    else
      (USB_GW="$ACTIVE_GW" /usr/local/sbin/fugu-finish-install </dev/null; echo $? > /tmp/finish.rc) 2>&1 \
        | tee /tmp/firstboot.log /dev/tty0 >/dev/null || true
    fi
    if [ "$(cat /tmp/finish.rc 2>/dev/null)" = "0" ]; then
      exit 0
    fi
    msg "[FUGU] ERROR: fugu-finish-install failed (see /tmp/firstboot.log)! Opening rescue shells..."
    break
  fi
  sleep 2
done

if [ -c /dev/ttyGS0 ]; then
  (while true; do /bin/bash </dev/ttyGS0 >/dev/ttyGS0 2>&1; sleep 1; done) &
fi
exec /bin/bash </dev/tty0 >/dev/tty0 2>&1
EOF

cat > "$TMPDIR/fugu-finish-install" << 'EOF'
#!/usr/bin/env bash
set -euo pipefail

USB_GW="${USB_GW:-10.77.0.1}"

echo "=== [1/4] Syncing UTC clock ==="
if [ "$(/bin/date -u +%Y)" -lt 2026 ]; then
  if exec 3<>/dev/tcp/archive.ubuntu.com/80 2>/dev/null; then
    printf "HEAD / HTTP/1.0\r\nHost: archive.ubuntu.com\r\nConnection: close\r\n\r\n" >&3
    HTTP_DATE="$(tr -d '\r' <&3 | sed -n 's/^[Dd]ate:[[:space:]]*//p;T;q' || true)"
    exec 3<&- 3>&-
    [ -n "$HTTP_DATE" ] && /bin/date -u -s "$HTTP_DATE" >/dev/null 2>&1 || true
  fi
  hwclock -w -u 2>/dev/null || true
fi
echo "Current UTC time: $(/bin/date -u)"

echo "=== [2/4] Installing standard Ubuntu 26.04 minimal system & fugu-support ==="
export DEBIAN_FRONTEND=noninteractive
if [ -f /etc/apt/sources.list.d/nexus-player-linux.list ] && [ ! -f /etc/ssl/certs/ca-certificates.crt ]; then
  mv /etc/apt/sources.list.d/nexus-player-linux.list /etc/apt/sources.list.d/nexus-player-linux.list.bootstrap
fi

apt-get update </dev/null
apt-get install -y --no-install-recommends </dev/null \
  ubuntu-minimal ca-certificates \
  systemd systemd-sysv systemd-resolved systemd-timesyncd libpam-systemd dbus \
  initramfs-tools zstd systemd-zram-generator \
  openssh-server curl gpg \
  iw wpasupplicant wireless-regdb bluez \
  alsa-utils bsdextrautils util-linux-extra pciutils usbutils nano htop

if [ -f /etc/apt/sources.list.d/nexus-player-linux.list.bootstrap ]; then
  mv /etc/apt/sources.list.d/nexus-player-linux.list.bootstrap /etc/apt/sources.list.d/nexus-player-linux.list
  apt-get update </dev/null
fi

if ls /root/local-debs/*.deb >/dev/null 2>&1; then
  apt-get install -y --no-install-recommends /root/local-debs/*.deb </dev/null
  rm -rf /root/local-debs
else
  apt-get install -y --no-install-recommends fugu-support </dev/null
fi
apt-get clean

# Remove temporary first-boot BusyBox shims now that full Ubuntu packages are installed
rm -f /usr/local/sbin/ip /usr/local/sbin/ping /usr/local/sbin/ifconfig \
      /usr/local/sbin/route /usr/local/sbin/udhcpc /usr/local/sbin/ntpd \
      /usr/local/sbin/hwclock /usr/local/sbin/wget /usr/local/bin/busybox

echo "=== [3/4] Configuring standard Ubuntu user (fugu/fugu) & Netplan ==="
echo "fugu" > /etc/hostname
echo "LANG=C.UTF-8" > /etc/default/locale

cat > /etc/hosts << 'HOSTS'
127.0.0.1	localhost
127.0.1.1	fugu
::1		localhost ip6-localhost ip6-loopback
HOSTS

cat > /etc/fstab << 'FSTAB'
/dev/mmcblk0p11	/	ext4	defaults,noatime,errors=remount-ro	0	1
FSTAB

if ! id -u fugu >/dev/null 2>&1; then
  useradd -m -s /bin/bash -G sudo,adm,dialout,netdev,audio,video,render,input fugu
fi
echo "fugu:fugu" | chpasswd
echo "root:fugu" | chpasswd

mkdir -p /etc/ssh/sshd_config.d /etc/netplan
cat > /etc/ssh/sshd_config.d/50-fugu.conf << 'SSHCONF'
PasswordAuthentication yes
SSHCONF

cat > /etc/issue << 'ISSUE'
========================================================================
 Ubuntu 26.04 LTS (\s \r \m) — ASUS/Google Nexus Player (fugu)
 Bootloader: U-Boot SFI -> ACPI   |   Default login: fugu / fugu
 Wi-Fi (wlan0):              \4{wlan0}
 USB Gadget (usb0 / SSH):    \4{usb0}  (ttyGS0 serial active)
========================================================================

ISSUE

cat > /etc/netplan/10-fugu-usb.yaml << NETPLAN
network:
  version: 2
  renderer: networkd
  ethernets:
    usb0:
      addresses:
        - 169.254.77.2/16
        - 10.77.0.2/24
        - 192.168.2.2/24
      routes:
        - to: default
          via: ${USB_GW}
          metric: 200
      nameservers:
        addresses: [__HOST_DNS__, 1.1.1.1]
      optional: true
NETPLAN
chmod 0600 /etc/netplan/10-fugu-usb.yaml

systemctl enable systemd-networkd.service systemd-resolved.service \
  systemd-timesyncd.service ssh.service bluetooth.service

echo "=== [4/4] Finalizing systemd init & rebooting into Ubuntu 26.04 LTS ==="
ln -sf ../run/systemd/resolve/stub-resolv.conf /etc/resolv.conf
ln -sf /lib/systemd/systemd /sbin/init
rm -f /usr/local/sbin/fugu-finish-install
dd if=/dev/zero of=/dev/mem bs=8 count=1 seek=33554400 conv=notrunc 2>/dev/null || true
echo pci > /sys/kernel/reboot/type || true
sync
echo "[FUGU] First-boot Ubuntu 26.04 LTS setup complete! Rebooting in 3 seconds..." | tee /dev/kmsg || true
sleep 3
reboot -f
EOF

sed -i.bak "s/__HOST_DNS__/$HOST_DNS/g" "$TMPDIR/firstboot-init" "$TMPDIR/fugu-finish-install"
rm -f "$TMPDIR"/*.bak
adb push "$TMPDIR/firstboot-init" /mnt/ubuntu/sbin/init
adb push "$TMPDIR/fugu-finish-install" /mnt/ubuntu/usr/local/sbin/fugu-finish-install
adb shell 'chmod 0755 /mnt/ubuntu/sbin/init /mnt/ubuntu/usr/local/sbin/fugu-finish-install'

echo "=== [6/6] Flashing standalone U-Boot boot image to /dev/block/mmcblk0p1 ==="
OUT6="$(adb shell '
set -e
dd if=/tmp/fugu-uboot-standalone.img of=/dev/block/mmcblk0p1 bs=4096 conv=fsync
sync
umount /mnt/ubuntu
sync
echo FUGU_PREP_STEP6_OK
')"
printf "%s\n" "$OUT6"
if ! printf "%s\n" "$OUT6" | grep -q "FUGU_PREP_STEP6_OK"; then
  echo "ERROR: Failed to flash boot image or cleanly unmount /mnt/ubuntu!" >&2
  exit 1
fi

echo ""
echo "eMMC preparation complete! Rebooting into hands-free first-boot setup..."
adb reboot
