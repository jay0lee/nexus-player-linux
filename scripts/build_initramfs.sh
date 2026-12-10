#!/opt/homebrew/bin/bash
set -euo pipefail
export PATH="/opt/homebrew/opt/gnu-sed/libexec/gnubin:/opt/homebrew/opt/cpio/bin:/opt/homebrew/bin:$PATH"

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
WORK="$ROOT_DIR/initramfs-work"
ROOT="$WORK/rootfs"
DUMP="$ROOT_DIR/device-dump"
APKD="$WORK/alpine-pkgs/root"

rm -rf "$ROOT"
mkdir -p "$ROOT"/{bin,sbin,usr/bin,usr/sbin,lib,usr/lib,usr/share/udhcpc,etc,proc,sys,dev,tmp,run,root,mnt,lib/firmware/brcm}

cp "$WORK/busybox" "$ROOT/bin/busybox"
chmod 0755 "$ROOT/bin/busybox"
ln -sf busybox "$ROOT/bin/sh"

# Bundle musl + iw + mke2fs/e2fsck for Wi-Fi ("${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}") & ext4 formatting
cp -a "$APKD/lib/"* "$ROOT/lib/"
cp -a "$APKD/usr/lib/"*.so* "$ROOT/usr/lib/"
cp -a "$APKD/usr/sbin/iw" "$ROOT/usr/sbin/iw"
cp -a "$APKD/sbin/mke2fs" "$ROOT/sbin/mke2fs"
cp -a "$APKD/sbin/e2fsck" "$ROOT/sbin/e2fsck" 2>/dev/null || true
ln -sf mke2fs "$ROOT/sbin/mkfs.ext4"

# udhcpc DHCP hook script
cat > "$ROOT/usr/share/udhcpc/default.script" << 'UDHCPEOF'
#!/bin/sh
case "$1" in
  deconfig)
    ip addr flush dev "$interface"
    ;;
  bound|renew)
    ip addr flush dev "$interface"
    ip addr add "$ip/${mask:-24}" dev "$interface"
    if [ -n "${router:-}" ]; then
      for r in $router; do
        ip route replace default via "$r" dev "$interface"
        break
      done
    fi
    if [ -n "${dns:-}" ]; then
      : > /etc/resolv.conf
      for d in $dns; do
        echo "nameserver $d" >> /etc/resolv.conf
      done
    fi
    ;;
esac
UDHCPEOF
chmod 0755 "$ROOT/usr/share/udhcpc/default.script"

# Bundle Broadcom BCM4354 Wi-Fi & Bluetooth firmware + Nexus Player board NVRAM
cp "$DUMP/mainline-brcm/brcmfmac4354-sdio.bin" "$ROOT/lib/firmware/brcm/brcmfmac4354-sdio.bin"
curl -sfL --max-time 8 -o "$ROOT/lib/firmware/brcm/brcmfmac4354-sdio.clm_blob" \
  "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/cypress/cyfmac4354-sdio.clm_blob" || rm -f "$ROOT/lib/firmware/brcm/brcmfmac4354-sdio.clm_blob"

cp "$DUMP/wifi/wifi/bcmdhd.cal" "$ROOT/lib/firmware/brcm/brcmfmac4354-sdio.txt"
if [ -f "$DUMP/factory-files/fac/wifi/mac.txt" ]; then
  RAW_MAC=$(tr -d '\r\n ' < "$DUMP/factory-files/fac/wifi/mac.txt")
  if [ "${#RAW_MAC}" -eq 12 ]; then
    FMT_MAC="${RAW_MAC:0:2}:${RAW_MAC:2:2}:${RAW_MAC:4:2}:${RAW_MAC:6:2}:${RAW_MAC:8:2}:${RAW_MAC:10:2}"
    sed -i "s/^macaddr=.*/macaddr=${FMT_MAC}/" "$ROOT/lib/firmware/brcm/brcmfmac4354-sdio.txt" || true
  fi
fi
cp "$ROOT/lib/firmware/brcm/brcmfmac4354-sdio.txt" "$ROOT/lib/firmware/brcm/brcmfmac4354-sdio.U-BOOT-FUGUACPI.txt"

# Bluetooth firmware (BCM4354 / BCM4350C0)
cp "$DUMP/firmware/firmware/BCM4350C0.hcd" "$ROOT/lib/firmware/brcm/BCM4350C0.hcd"
cp "$DUMP/firmware/firmware/BCM4350C0.hcd" "$ROOT/lib/firmware/brcm/BCM2E95.hcd"
cp "$DUMP/firmware/firmware/BCM4350C0.hcd" "$ROOT/lib/firmware/brcm/BCM.hcd"

cat > "$ROOT/init" << 'EOF'
#!/bin/busybox sh
/bin/busybox --install -s /bin

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mkdir -p /dev/pts /dev/shm /sys/kernel/config /sys/fs/pstore /sys/kernel/debug
mount -t devpts devpts /dev/pts
mount -t tmpfs tmpfs /tmp
mount -t tmpfs tmpfs /run
mount -t configfs configfs /sys/kernel/config 2>/dev/null || true
mount -t pstore pstore /sys/fs/pstore 2>/dev/null || true
mount -t debugfs debugfs /sys/kernel/debug 2>/dev/null || true

hostname fugu-mainline
echo 7 > /proc/sys/kernel/printk
ip link set lo up 2>/dev/null || true

log_both() {
  echo "$*" > /dev/kmsg 2>/dev/null || true
  echo "$*" > /dev/tty0 2>/dev/null || true
  echo "$*"
}

log_both "================================================================"
log_both " [FUGU] MAINLINE LINUX $(uname -r) ($(uname -m)) BOOTED VIA ACPI!"
log_both "================================================================"

sleep 2

# 1. Bring up USB Composite Gadget (CDC ACM serial + CDC NCM network) over Micro-USB
setup_usb_gadget() {
  UDC=$(ls /sys/class/udc 2>/dev/null | head -n 1)
  if [ -z "$UDC" ]; then
    log_both "[FUGU-USB] WARNING: No UDC found in /sys/class/udc!"
    return 1
  fi
  log_both "[FUGU-USB] Configuring ConfigFS USB Gadget on UDC=$UDC..."
  G=/sys/kernel/config/usb_gadget/fugu
  mkdir -p "$G"
  echo 0x1d6b > "$G/idVendor"
  echo 0x0104 > "$G/idProduct"
  echo 0x0200 > "$G/bcdUSB"
  echo 0xef   > "$G/bDeviceClass"
  echo 0x02   > "$G/bDeviceSubClass"
  echo 0x01   > "$G/bDeviceProtocol"

  mkdir -p "$G/strings/0x409"
  echo "FUGU0001"               > "$G/strings/0x409/serialnumber"
  echo "ASUS/Google"            > "$G/strings/0x409/manufacturer"
  echo "Nexus Player Mainline"  > "$G/strings/0x409/product"

  mkdir -p "$G/configs/c.1/strings/0x409"
  echo "ACM+NCM" > "$G/configs/c.1/strings/0x409/configuration"
  echo 500       > "$G/configs/c.1/MaxPower"

  if mkdir -p "$G/functions/acm.usb0" 2>/dev/null; then
    ln -sf "$G/functions/acm.usb0" "$G/configs/c.1/"
  fi
  if mkdir -p "$G/functions/ncm.usb0" 2>/dev/null; then
    echo "02:f0:67:00:00:02" > "$G/functions/ncm.usb0/dev_addr" 2>/dev/null || true
    echo "02:f0:67:00:00:01" > "$G/functions/ncm.usb0/host_addr" 2>/dev/null || true
    ln -sf "$G/functions/ncm.usb0" "$G/configs/c.1/"
  fi

  echo "" > "$G/UDC" 2>/dev/null || true
  sleep 1
  echo "$UDC" > "$G/UDC"
  sleep 1

  if ip link show usb0 >/dev/null 2>&1; then
    ip addr add 10.77.0.2/24 dev usb0 2>/dev/null || true
    ip link set usb0 up
    log_both "[FUGU-USB] usb0 UP @ 10.77.0.2/24"
  fi
}

# 2. Connect Broadcom BCM4354 Wi-Fi (wlan0) to open "${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}" network
setup_wifi() {
  if ! ip link show wlan0 >/dev/null 2>&1; then
    log_both "[FUGU-WIFI] wlan0 not ready yet"
    return 1
  fi
  ip link set wlan0 up
  /usr/sbin/iw dev wlan0 set power_save off 2>/dev/null || true
  log_both "[FUGU-WIFI] Connecting wlan0 to open SSID '${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}'..."
  for attempt in 1 2 3 4; do
    /usr/sbin/iw dev wlan0 connect "${WIFI_SSID:-YOUR_OPEN_WIFI_SSID}" 2>/dev/null || true
    sleep 2
    if ! /usr/sbin/iw dev wlan0 link 2>/dev/null | grep -q "Not connected"; then
      udhcpc -i wlan0 -t 5 -T 2 -n -q -s /usr/share/udhcpc/default.script 2>/dev/null || true
      break
    fi
  done
  WLAN_IP=$(ip -4 addr show wlan0 2>/dev/null | awk '/inet / {print $2}')
  log_both "[FUGU-WIFI] wlan0 status: $(/usr/sbin/iw dev wlan0 link 2>/dev/null | tr '\n' ' ') IP=${WLAN_IP:-NONE}"
}

setup_usb_gadget || true
setup_wifi || true
telnetd -l /bin/sh -p 23 2>/dev/null || true

# Generate comprehensive hardware verification report
{
  echo "=== UNAME ==="
  uname -a
  echo "=== CPUS ($(nproc)) & MEMORY ==="
  grep -E "processor|model name" /proc/cpuinfo
  head -n 3 /proc/meminfo
  echo "=== NETWORK INTERFACES & IPS ==="
  ip -4 addr show
  echo "=== PARTITIONS (eMMC) ==="
  cat /proc/partitions
  echo "=== BLUETOOTH / UDC / WATCHDOG ==="
  ls -1 /sys/class/bluetooth/ /sys/class/udc/ /sys/class/watchdog/ 2>/dev/null
  echo "=== DWC3 / ULPI / GADGET DMESG ==="
  dmesg | grep -i -E "dwc3|ulpi|udc|gadget|119e" | tail -n 15
} > /tmp/fugu-report.txt 2>&1

cat /tmp/fugu-report.txt > /dev/tty0 2>/dev/null || true

# Start interactive root shells on HDMI (/dev/tty0) and USB ACM serial (/dev/ttyGS0)
if [ -c /dev/tty0 ]; then
  setsid sh -c 'exec sh </dev/tty0 >/dev/tty0 2>&1' &
fi

while true; do
  if [ -c /dev/ttyGS0 ]; then
    setsid sh -c 'stty raw -echo </dev/ttyGS0 2>/dev/null || stty -F /dev/ttyGS0 115200 2>/dev/null || true; echo "FUGU_MAINLINE_READY"; exec sh </dev/ttyGS0 >/dev/ttyGS0 2>&1'
  fi
  sleep 2
done
EOF
chmod 0755 "$ROOT/init"

cd "$ROOT"
find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "$WORK/initrd-fugu-diag.cpio.gz"
ls -lh "$WORK/initrd-fugu-diag.cpio.gz"
