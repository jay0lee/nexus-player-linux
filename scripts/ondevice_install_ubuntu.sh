#!/bin/sh
set -eu

DEV="/dev/mmcblk0p11"
MNT="/mnt/ubuntu"
STAGE="${1:-/mnt/cache}"

log() {
  echo "[UBUNTU-INSTALL] $*" > /dev/tty0 2>/dev/null || echo "[UBUNTU-INSTALL] $*"
}

if [ ! -f "$STAGE/ubuntu-base.tar.gz" ] || [ ! -f "$STAGE/vmlinuz" ] || [ ! -f "$STAGE/initrd.img" ]; then
  log "Staging files not found in $STAGE; recovering vmlinuz/initrd from mmcblk0p1 and fetching Ubuntu 26.04 tarball over Wi-Fi..."
  STAGE="/tmp/fugu-stage"
  mkdir -p "$STAGE"
  dd if=/dev/mmcblk0p1 bs=2048 skip=1 count=5501 2>/dev/null | head -c 11265024 > "$STAGE/vmlinuz"
  dd if=/dev/mmcblk0p1 bs=2048 skip=5502 count=737 2>/dev/null | head -c 1507395 > "$STAGE/initrd.img"
  wget -O "$STAGE/ubuntu-base.tar.gz" \
    "http://cdimage.ubuntu.com/ubuntu-base/releases/26.04/release/ubuntu-base-26.04-base-amd64.tar.gz" > /dev/tty0 2>&1
fi

for req in ubuntu-base.tar.gz vmlinuz initrd.img; do
  if [ ! -s "$STAGE/$req" ]; then
    log "ERROR: Missing or empty $STAGE/$req"
    exit 1
  fi
done

log "Setting baseline UTC clock and syncing via NTP over '${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}' Wi-Fi..."
date -u -s "2026-12-10 02:55:00" >/dev/null 2>&1 || true
ntpd -n -q -p pool.ntp.org >/dev/null 2>&1 || ntpd -n -q -p time.google.com >/dev/null 2>&1 || true
hwclock -w -u >/dev/null 2>&1 || true
log "Current UTC clock: $(date -u)"

log "Formatting $DEV (6.0 GiB userdata) as ext4 (U-Boot ext4load compatible)..."
umount "$DEV" 2>/dev/null || true
/sbin/mke2fs -F -t ext4 -L ubuntu-fugu -O ^metadata_csum_seed,^orphan_file "$DEV"

mkdir -p "$MNT"
mount -t ext4 -o rw,noatime "$DEV" "$MNT"

log "Extracting official Ubuntu 26.04 LTS (amd64) base rootfs as uid=0 root..."
tar --numeric-owner -xzpf "$STAGE/ubuntu-base.tar.gz" -C "$MNT"

log "Installing Mainline Linux 6.18.67 kernel, initrd, and BCM4354 Wi-Fi/BT firmware..."
mkdir -p "$MNT/boot" "$MNT/lib/firmware/brcm" "$MNT/usr/lib/firmware/brcm"
cp "$STAGE/vmlinuz" "$MNT/boot/vmlinuz"
if [ -f /usr/share/fugu-initrd.cpio.gz ]; then
  cp /usr/share/fugu-initrd.cpio.gz "$MNT/boot/initrd.img"
else
  cp "$STAGE/initrd.img" "$MNT/boot/initrd.img"
fi
cp -a /lib/firmware/brcm/* "$MNT/lib/firmware/brcm/" 2>/dev/null || true
cp -a /lib/firmware/brcm/* "$MNT/usr/lib/firmware/brcm/" 2>/dev/null || true

# Prepare chroot mounts, DNS, and policy-rc.d (prevent daemons starting inside chroot)
mount --bind /dev "$MNT/dev"
mount --bind /dev/pts "$MNT/dev/pts"
mount -t proc proc "$MNT/proc"
mount -t sysfs sysfs "$MNT/sys"
mount -t tmpfs tmpfs "$MNT/run"

rm -f "$MNT/etc/resolv.conf"
if [ -s /etc/resolv.conf ]; then
  cp /etc/resolv.conf "$MNT/etc/resolv.conf"
else
  printf "nameserver 1.1.1.1\nnameserver 8.8.8.8\n" > "$MNT/etc/resolv.conf"
fi

cat > "$MNT/usr/sbin/policy-rc.d" << 'EOF'
#!/bin/sh
exit 101
EOF
chmod 0755 "$MNT/usr/sbin/policy-rc.d"

log "Running native x86_64 apt-get update & installing systemd, Wi-Fi, SSH, BlueZ, sudo..."
chroot "$MNT" /usr/bin/env DEBIAN_FRONTEND=noninteractive PATH=/usr/sbin:/usr/bin:/sbin:/bin sh -c '
set -eu
apt-get update
apt-get install -y --no-install-recommends \
  systemd systemd-sysv systemd-timesyncd udev dbus kmod \
  login passwd sudo adduser util-linux e2fsprogs \
  iproute2 iputils-ping netbase \
  wpasupplicant iw wireless-regdb \
  openssh-server bluez \
  ca-certificates curl nano less procps
apt-get clean
' > /dev/tty0 2>&1

rm -f "$MNT/usr/sbin/policy-rc.d"

log "Configuring user fugu/fugu (sudo), hostname, fstab, zram, USB gadget, and '${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}' Wi-Fi..."
echo "fugu" > "$MNT/etc/hostname"
cat > "$MNT/etc/hosts" << 'EOF'
127.0.0.1	localhost
127.0.1.1	fugu
::1		localhost ip6-localhost ip6-loopback
EOF

cat > "$MNT/etc/fstab" << 'EOF'
/dev/mmcblk0p11	/	ext4	defaults,noatime,errors=remount-ro	0	0
EOF

# Seed systemd-timesyncd clock file so boot timestamps start >= 2026 even before NTP
mkdir -p "$MNT/var/lib/systemd/timesync" "$MNT/etc/tmpfiles.d"
touch "$MNT/var/lib/systemd/timesync/clock"
echo 'w /sys/kernel/reboot/type - - - - pci' > "$MNT/etc/tmpfiles.d/fugu-reboot.conf"

# Create fugu/fugu sudo user
chroot "$MNT" /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin sh -c '
set -eu
if ! id fugu >/dev/null 2>&1; then
  useradd -m -s /bin/bash -G sudo,adm,dialout,video fugu
fi
echo "fugu:fugu" | chpasswd
echo "root:fugu" | chpasswd
'

# Ensure password SSH login works out of the box for user fugu
mkdir -p "$MNT/etc/ssh/sshd_config.d"
cat > "$MNT/etc/ssh/sshd_config.d/50-fugu.conf" << 'EOF'
PasswordAuthentication yes
EOF

# Custom /etc/issue showing live "${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}" Wi-Fi IP on the 1080p HDMI login screen
cat > "$MNT/etc/issue" << 'EOF'
========================================================================
 Ubuntu 26.04 LTS (\s \r \m) — ASUS/Google Nexus Player (fugu)
 Bootloader: U-Boot SFI -> ACPI   |   Default login: fugu / fugu
 Wi-Fi (wlan0 - "${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}"): \4{wlan0}
 USB Gadget (usb0 / SSH):    \4{usb0}  (ttyGS0 serial active)
========================================================================

EOF

# 1. ZRAM 512 MiB compressed swap service for 1 GiB RAM
mkdir -p "$MNT/usr/local/sbin"
cat > "$MNT/usr/local/sbin/fugu-zram-setup.sh" << 'EOF'
#!/bin/sh
if [ -b /dev/zram0 ]; then
  echo zstd > /sys/block/zram0/comp_algorithm 2>/dev/null || true
  echo 536870912 > /sys/block/zram0/disksize 2>/dev/null && mkswap /dev/zram0 && swapon -p 100 /dev/zram0
fi
EOF
chmod 0755 "$MNT/usr/local/sbin/fugu-zram-setup.sh"

cat > "$MNT/etc/systemd/system/fugu-zram.service" << 'EOF'
[Unit]
Description=Nexus Player ZRAM Compressed Swap (512 MiB)
After=local-fs.target

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/local/sbin/fugu-zram-setup.sh

[Install]
WantedBy=multi-user.target
EOF

# 2. USB Composite Gadget (CDC ACM ttyGS0 + CDC NCM usb0 @ 10.77.0.2/24)
cat > "$MNT/usr/local/sbin/fugu-usb-gadget.sh" << 'EOF'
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
EOF
chmod 0755 "$MNT/usr/local/sbin/fugu-usb-gadget.sh"

cat > "$MNT/etc/systemd/system/fugu-usb-gadget.service" << 'EOF'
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
EOF

# 3. Open Wi-Fi ("${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}") via wpa_supplicant + systemd-networkd DHCP + issue IP refresh
mkdir -p "$MNT/etc/wpa_supplicant" "$MNT/etc/systemd/network"
cat > "$MNT/etc/wpa_supplicant/wpa_supplicant-wlan0.conf" << 'EOF'
ctrl_interface=/run/wpa_supplicant
update_config=1

network={
    ssid="${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}"
    key_mgmt=NONE
}
EOF
chmod 0600 "$MNT/etc/wpa_supplicant/wpa_supplicant-wlan0.conf"

cat > "$MNT/etc/systemd/network/20-wlan0.network" << 'EOF'
[Match]
Name=wlan0

[Network]
DHCP=yes

[DHCPv4]
RouteMetric=100
EOF

cat > "$MNT/etc/systemd/network/10-usb0.network" << 'EOF'
[Match]
Name=usb0

[Network]
Address=169.254.77.2/16
Address=10.77.0.2/24
EOF

cat > "$MNT/usr/local/sbin/fugu-wifi-keeper.sh" << 'EOF'
#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin

i=0
while [ ! -d /sys/class/net/wlan0 ] && [ "$i" -lt 30 ]; do
  sleep 1
  i=$((i + 1))
done
[ -d /sys/class/net/wlan0 ] || exit 0

ip link set wlan0 up 2>/dev/null || true
iw dev wlan0 set power_save off 2>/dev/null || true

LAST_IP=""
while true; do
  if iw dev wlan0 link 2>/dev/null | grep -q "Not connected"; then
    ip link set wlan0 up 2>/dev/null || true
    iw dev wlan0 set power_save off 2>/dev/null || true
    iw dev wlan0 connect "${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}" 2>/dev/null || true
  fi
  CUR_IP=$(ip -4 -o addr show dev wlan0 scope global 2>/dev/null | awk '{print $4}' | head -n 1)
  if [ -n "$CUR_IP" ] && [ "$CUR_IP" != "$LAST_IP" ]; then
    LAST_IP="$CUR_IP"
    iw dev wlan0 set power_save off 2>/dev/null || true
    if ! who 2>/dev/null | grep -q ' tty1 '; then
      systemctl restart getty@tty1.service 2>/dev/null || true
    fi
  fi
  sleep 3
done
EOF
chmod 0755 "$MNT/usr/local/sbin/fugu-wifi-keeper.sh"

cat > "$MNT/etc/systemd/system/fugu-wifi-tuning.service" << 'EOF'
[Unit]
Description=Nexus Player BCM4354 Wi-Fi Keeper & tty1 IP Banner Refresh
After=systemd-networkd.service

[Service]
Type=simple
ExecStart=/usr/local/sbin/fugu-wifi-keeper.sh
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
EOF

chroot "$MNT" /usr/bin/env PATH=/usr/sbin:/usr/bin:/sbin:/bin sh -c '
set -eu
systemctl enable fugu-zram.service
systemctl enable fugu-usb-gadget.service
systemctl enable fugu-wifi-tuning.service
systemctl enable serial-getty@ttyGS0.service
systemctl enable getty@tty1.service
systemctl enable systemd-networkd.service
systemctl enable systemd-timesyncd.service || true
systemctl disable wpa_supplicant.service wpa_supplicant@wlan0.service || true
systemctl enable ssh.service || systemctl enable sshd.service || true
'

# Reliable DNS resolvers (works both standalone and with systemd-networkd)
rm -f "$MNT/etc/resolv.conf"
cat > "$MNT/etc/resolv.conf" << 'EOF'
nameserver 1.1.1.1
nameserver 1.1.1.1
nameserver 8.8.8.8
EOF

log "Verifying installed boot files & /sbin/init..."
ls -lh "$MNT/boot/vmlinuz" "$MNT/boot/initrd.img" "$MNT/sbin/init" > /dev/tty0 2>&1

umount "$MNT/run" "$MNT/sys" "$MNT/proc" "$MNT/dev/pts" "$MNT/dev"
sync
umount "$MNT"
sync

log "SUCCESS: Ubuntu 26.04 LTS (amd64) installed cleanly on $DEV!"
