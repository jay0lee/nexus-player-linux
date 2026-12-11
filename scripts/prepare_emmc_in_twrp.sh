#!/usr/bin/env bash
# Prepare the Nexus Player (fugu) eMMC for Ubuntu 26.04 LTS while booted into TWRP.
# Works identically whether dist/ came from GitHub Release prebuilt binaries (Option A)
# or from compiling U-Boot & Linux from source (Option B).
#
# Expected files in ./dist/ (override with DIST_DIR=...):
#   - fugu-uboot-standalone-oss.img  (or fugu-uboot-standalone.img)
#   - initrd-ubuntu-fugu-oss.cpio.gz (or initrd-ubuntu-fugu.cpio.gz)
#   - vmlinuz-7.0*-fugu              (or vmlinuz-fugu)
#
# Optional (installed via signed APT repository automatically during fugu-finish-install,
# or from ./dist/*.deb if building offline from source):
#   - *.deb
#   - BRCM_DIR=./brcm-firmware  (user-extracted Broadcom BCM4354 Wi-Fi/BT firmware)
#   - UBUNTU_TARBALL=./ubuntu-base-26.04-base-amd64.tar.gz
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
DIST_DIR="${DIST_DIR:-$ROOT_DIR/dist}"
BRCM_DIR="${BRCM_DIR:-$ROOT_DIR/brcm-firmware}"
UBUNTU_TARBALL="${UBUNTU_TARBALL:-$ROOT_DIR/ubuntu-base-26.04-base-amd64.tar.gz}"

STANDALONE_IMG="$DIST_DIR/fugu-uboot-standalone-oss.img"
[ -f "$DIST_DIR/fugu-uboot-standalone.img" ] && STANDALONE_IMG="$DIST_DIR/fugu-uboot-standalone.img"

BASE_INITRD="$DIST_DIR/initrd-ubuntu-fugu-oss.cpio.gz"
[ -f "$DIST_DIR/initrd-ubuntu-fugu.cpio.gz" ] && BASE_INITRD="$DIST_DIR/initrd-ubuntu-fugu.cpio.gz"

VMLINUZ="$DIST_DIR/vmlinuz-fugu"
if [ ! -f "$VMLINUZ" ]; then
  VMLINUZ="$(ls -1 "$DIST_DIR"/vmlinuz-*-fugu 2>/dev/null | sort -V | tail -n 1 || true)"
fi

for req in "$STANDALONE_IMG" "$BASE_INITRD" "${VMLINUZ:-$DIST_DIR/vmlinuz-fugu}" "$UBUNTU_TARBALL"; do
  if [ ! -f "$req" ]; then
    echo "ERROR: Missing required file: $req" >&2
    exit 1
  fi
done

echo "=== [1/5] Checking ADB connection to TWRP ==="
adb wait-for-recovery
# Wait for TWRP's initial MTP/ADB USB gadget re-enumeration to settle (~8-10s on cold TWRP boot)
for _ in $(seq 1 15); do
  if adb shell "grep -q 'MTP Enabled' /tmp/recovery.log 2>/dev/null" 2>/dev/null; then
    sleep 2
    break
  fi
  sleep 1
done
adb wait-for-recovery

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

FINAL_INITRD="$TMPDIR/initrd.img"
if [ -d "$BRCM_DIR" ] && [ -n "$(ls -A "$BRCM_DIR" 2>/dev/null)" ]; then
  echo "=== [2/5] Appending your extracted Broadcom Wi-Fi/BT firmware to initrd.img ==="
  "$ROOT_DIR/scripts/append_brcm_firmware.sh" "$BASE_INITRD" "$BRCM_DIR" "$FINAL_INITRD"
else
  echo "=== [2/5] No $BRCM_DIR found; using blob-free initrd (Micro-USB SSH/serial only) ==="
  cp "$BASE_INITRD" "$FINAL_INITRD"
fi

echo "=== [3/5] Formatting /dev/block/mmcblk0p11 (5.8 GiB ext4) and extracting Ubuntu 26.04 ==="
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
echo FUGU_PREP_STEP3_OK
')"
printf "%s\n" "$OUT"
if ! printf "%s\n" "$OUT" | grep -q "FUGU_PREP_STEP3_OK"; then
  echo "ERROR: Failed to format/mount /dev/block/mmcblk0p11 in TWRP!" >&2
  exit 1
fi

for deb in "$DIST_DIR"/*.deb; do
  [ -f "$deb" ] && adb push "$deb" /mnt/ubuntu/root/local-debs/ || true
done

if [ -d "$BRCM_DIR" ] && [ -n "$(ls -A "$BRCM_DIR" 2>/dev/null)" ]; then
  adb push "$BRCM_DIR"/. /mnt/ubuntu/lib/firmware/brcm/
fi

echo "=== [4/5] Installing first-boot bootstrap (Micro-USB serial + Ethernet + fugu-finish-install) ==="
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
  ip route add default via 10.77.0.1 dev usb0 2>/dev/null || true
fi

rm -f /etc/resolv.conf
cat > /etc/resolv.conf << 'DNS'
nameserver __HOST_DNS__
nameserver 1.1.1.1
nameserver 8.8.8.8
DNS

echo "" > /dev/tty0
echo "========================================================================" > /dev/tty0
echo " Nexus Player (fugu) Ubuntu 26.04 LTS — First-Boot Setup Shell" > /dev/tty0
echo " Connect via Micro-USB serial (/dev/cu.usbmodem* or /dev/ttyACM0 115200)" > /dev/tty0
echo " or USB keyboard, then run:  fugu-finish-install" > /dev/tty0
echo "========================================================================" > /dev/tty0

# Launch interactive shell on Micro-USB serial (/dev/ttyGS0) and HDMI (/dev/tty0)
if [ -c /dev/ttyGS0 ]; then
  (while true; do /bin/bash </dev/ttyGS0 >/dev/ttyGS0 2>&1; sleep 1; done) &
fi
exec /bin/bash </dev/tty0 >/dev/tty0 2>&1
EOF

cat > "$TMPDIR/fugu-finish-install" << 'EOF'
#!/usr/bin/env bash
set -euo pipefail

echo "=== [1/4] Checking internet connectivity & syncing UTC clock ==="
if ! ping -c 1 -W 3 1.1.1.1 >/dev/null 2>&1; then
  echo "No internet yet. Bring up Wi-Fi or USB internet sharing first, then re-run fugu-finish-install."
  echo "Tip (USB sharing from Linux host): ip route replace default via 10.77.0.1 dev usb0"
  echo "Tip (macOS Internet Sharing):      ip addr add 192.168.2.2/24 dev usb0 && ip route replace default via 192.168.2.1 dev usb0"
  exit 1
fi

if [ "$(/bin/date -u +%Y)" -lt 2026 ]; then
  echo "Syncing system clock (RTC was reset during recovery)..."
  ntpd -n -q -p 162.159.200.1 -p time.google.com -p pool.ntp.org >/dev/null 2>&1 || {
    HTTP_DATE="$( (wget -S --spider http://archive.ubuntu.com/ubuntu/ 2>&1 || true) | sed -n 's/^[[:space:]]*Date:[[:space:]]*//p;q' )"
    [ -n "$HTTP_DATE" ] && /bin/date -u -s "$HTTP_DATE" >/dev/null 2>&1 || true
  }
  hwclock -w -u 2>/dev/null || true
fi
echo "Current UTC time: $(/bin/date -u)"

echo "=== [2/4] Installing Ubuntu 26.04 packages & Nexus Player fugu-support via APT ==="
export DEBIAN_FRONTEND=noninteractive
if [ -f /etc/apt/sources.list.d/nexus-player-linux.list ] && [ ! -f /etc/ssl/certs/ca-certificates.crt ]; then
  mv /etc/apt/sources.list.d/nexus-player-linux.list /etc/apt/sources.list.d/nexus-player-linux.list.bootstrap
fi
apt-get update
apt-get install -y --no-install-recommends \
  ca-certificates systemd systemd-sysv systemd-resolved libpam-systemd dbus udev kmod initramfs-tools \
  openssh-server sudo locales curl gpg \
  iproute2 iputils-ping iw wpasupplicant wireless-regdb bluez \
  alsa-utils bsdextrautils nano vim-tiny htop net-tools

if [ -f /etc/apt/sources.list.d/nexus-player-linux.list.bootstrap ]; then
  mv /etc/apt/sources.list.d/nexus-player-linux.list.bootstrap /etc/apt/sources.list.d/nexus-player-linux.list
  apt-get update
fi

if ls /root/local-debs/*.deb >/dev/null 2>&1; then
  apt-get install -y --no-install-recommends /root/local-debs/*.deb
else
  apt-get install -y --no-install-recommends fugu-support
fi

# Remove temporary first-boot BusyBox shims now that full Ubuntu packages are installed
rm -f /usr/local/sbin/ip /usr/local/sbin/ping /usr/local/sbin/ifconfig \
      /usr/local/sbin/route /usr/local/sbin/udhcpc /usr/local/sbin/ntpd \
      /usr/local/sbin/hwclock /usr/local/sbin/wget /usr/local/bin/busybox

echo "=== [3/4] Configuring user (fugu/fugu), ZRAM, USB gadget, cpufreq, and bootguard ==="
echo "fugu" > /etc/hostname
echo "LANG=C.UTF-8" > /etc/default/locale
cat > /etc/fstab << 'FSTAB'
/dev/mmcblk0p11 / ext4 defaults,noatime,errors=remount-ro 0 1
FSTAB

if ! id -u fugu >/dev/null 2>&1; then
  useradd -m -s /bin/bash -G sudo,adm,dialout,netdev,audio,video,render,input fugu
fi
echo "fugu:fugu" | chpasswd
echo "root:fugu" | chpasswd

mkdir -p /etc/ssh/sshd_config.d /usr/local/sbin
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

cat > /etc/tmpfiles.d/fugu-reboot.conf << 'CONF'
w /sys/kernel/reboot/type - - - - pci
CONF

cat > /etc/tmpfiles.d/fugu-cpufreq.conf << 'CONF'
w /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor - - - - schedutil
w /sys/devices/system/cpu/cpu1/cpufreq/scaling_governor - - - - schedutil
w /sys/devices/system/cpu/cpu2/cpufreq/scaling_governor - - - - schedutil
w /sys/devices/system/cpu/cpu3/cpufreq/scaling_governor - - - - schedutil
CONF

cat > /etc/systemd/network/10-usb0.network << 'NET'
[Match]
Name=usb0
[Network]
Address=169.254.77.2/16
Address=10.77.0.2/24
DNS=__HOST_DNS__
DNS=1.1.1.1
[Route]
Gateway=10.77.0.1
Metric=200
NET

cat > /etc/systemd/network/20-wlan0.network << 'NET'
[Match]
Name=wlan0
[Network]
DHCP=ipv4
[DHCPv4]
RouteMetric=100
NET

cat > /usr/local/sbin/fugu-usb-gadget.sh << 'GADGET'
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
echo "FUGU0001"              > "$G/strings/0x409/serialnumber"
echo "ASUS/Google"           > "$G/strings/0x409/manufacturer"
echo "Nexus Player Ubuntu"   > "$G/strings/0x409/product"
echo "ACM+NCM"               > "$G/configs/c.1/strings/0x409/configuration"
echo 500                     > "$G/configs/c.1/MaxPower"
mkdir -p "$G/functions/acm.usb0" 2>/dev/null && ln -sf "$G/functions/acm.usb0" "$G/configs/c.1/" || true
if mkdir -p "$G/functions/ncm.usb0" 2>/dev/null; then
  echo "02:f0:67:00:00:02" > "$G/functions/ncm.usb0/dev_addr" 2>/dev/null || true
  echo "02:f0:67:00:00:01" > "$G/functions/ncm.usb0/host_addr" 2>/dev/null || true
  ln -sf "$G/functions/ncm.usb0" "$G/configs/c.1/" || true
fi
echo "$UDC" > "$G/UDC" 2>/dev/null || true
GADGET
chmod 0755 /usr/local/sbin/fugu-usb-gadget.sh

cat > /etc/systemd/system/fugu-usb-gadget.service << 'UNIT'
[Unit]
Description=Nexus Player ConfigFS USB Serial & Ethernet Gadget
After=sys-kernel-config.mount
Before=network-pre.target serial-getty@ttyGS0.service
[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/local/sbin/fugu-usb-gadget.sh
[Install]
WantedBy=multi-user.target
UNIT

cat > /usr/local/sbin/fugu-wifi-keeper.sh << 'WIFIKEEPER'
#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
i=0
while [ ! -d /sys/class/net/wlan0 ] && [ "$i" -lt 30 ]; do
  sleep 1
  i=$((i + 1))
done
[ -d /sys/class/net/wlan0 ] || exit 0
iw dev wlan0 set power_save off 2>/dev/null || true
LAST_IP=""
while true; do
  CUR_IP=$(ip -4 -o addr show dev wlan0 scope global 2>/dev/null | awk '{print $4}' | head -n 1)
  if [ -n "$CUR_IP" ] && [ "$CUR_IP" != "$LAST_IP" ]; then
    LAST_IP="$CUR_IP"
    iw dev wlan0 set power_save off 2>/dev/null || true
    if ! who 2>/dev/null | grep -q ' tty1 '; then
      systemctl restart getty@tty1.service 2>/dev/null || true
    fi
  fi
  sleep 5
done
WIFIKEEPER
chmod 0755 /usr/local/sbin/fugu-wifi-keeper.sh

cat > /etc/systemd/system/fugu-wifi-tuning.service << 'UNIT'
[Unit]
Description=Nexus Player BCM4354 Wi-Fi Power-Save Tuning & tty1 Banner Refresh
After=systemd-networkd.service
[Service]
Type=simple
ExecStart=/usr/local/sbin/fugu-wifi-keeper.sh
Restart=always
RestartSec=5
[Install]
WantedBy=multi-user.target
UNIT

cat > /etc/systemd/system/fugu-bootguard-clear.service << 'UNIT'
[Unit]
Description=Clear Nexus Player U-Boot DRAM Watchdog Bootguard Flag
After=multi-user.target
[Service]
Type=oneshot
ExecStart=/usr/bin/dd if=/dev/zero of=/dev/mem bs=8 count=1 seek=33554400 conv=notrunc
RemainAfterExit=yes
[Install]
WantedBy=multi-user.target
UNIT

cat > /etc/systemd/system/fugu-zram.service << 'UNIT'
[Unit]
Description=Configure 512 MiB ZRAM Swap
After=local-fs.target
[Service]
Type=oneshot
ExecStart=/bin/sh -c 'echo zstd > /sys/block/zram0/comp_algorithm 2>/dev/null || true; echo 536870912 > /sys/block/zram0/disksize && mkswap /dev/zram0 && swapon -p 100 /dev/zram0'
RemainAfterExit=yes
[Install]
WantedBy=multi-user.target
UNIT

printf "bnep\nuhid\n" > /etc/modules-load.d/fugu-bt.conf
systemctl enable systemd-networkd.service systemd-resolved.service ssh.service bluetooth.service \
  fugu-usb-gadget.service serial-getty@ttyGS0.service fugu-wifi-tuning.service \
  fugu-bootguard-clear.service fugu-zram.service

echo "=== [4/4] Restoring systemd as /sbin/init and rebooting into Ubuntu 26.04 LTS ==="
ln -sf ../run/systemd/resolve/stub-resolv.conf /etc/resolv.conf
ln -sf /lib/systemd/systemd /sbin/init
dd if=/dev/zero of=/dev/mem bs=8 count=1 seek=33554400 conv=notrunc 2>/dev/null || true
echo pci > /sys/kernel/reboot/type || true
sync
echo "Done! Rebooting in 3 seconds..."
sleep 3
reboot -f
EOF

sed -i.bak "s/__HOST_DNS__/$HOST_DNS/g" "$TMPDIR/firstboot-init" "$TMPDIR/fugu-finish-install"
rm -f "$TMPDIR"/*.bak
adb push "$TMPDIR/firstboot-init" /mnt/ubuntu/sbin/init
adb push "$TMPDIR/fugu-finish-install" /mnt/ubuntu/usr/local/sbin/fugu-finish-install
adb shell 'chmod 0755 /mnt/ubuntu/sbin/init /mnt/ubuntu/usr/local/sbin/fugu-finish-install'

echo "=== [5/5] Flashing standalone U-Boot boot image to /dev/block/mmcblk0p1 ==="
OUT5="$(adb shell '
set -e
dd if=/tmp/fugu-uboot-standalone.img of=/dev/block/mmcblk0p1 bs=4096 conv=fsync
sync
umount /mnt/ubuntu
sync
echo FUGU_PREP_STEP5_OK
')"
printf "%s\n" "$OUT5"
if ! printf "%s\n" "$OUT5" | grep -q "FUGU_PREP_STEP5_OK"; then
  echo "ERROR: Failed to flash boot image or cleanly unmount /mnt/ubuntu!" >&2
  exit 1
fi
echo ""
echo "eMMC preparation complete! Rebooting into first-boot setup shell..."
adb reboot
