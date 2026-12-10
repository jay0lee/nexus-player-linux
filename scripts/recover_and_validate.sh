#!/opt/homebrew/bin/bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
FASTBOOT="/opt/homebrew/bin/fastboot"
RESCUE_IMG="$ROOT_DIR/fugu-uboot-ram-rescue.img"
STANDALONE_IMG="$ROOT_DIR/fugu-uboot-standalone.img"
DEB_TAR="$ROOT_DIR/build/deb-stage/linux-image-6.18.67-fugu_6.18.67-1_amd64.tar.gz"
INITRD_IMG="$ROOT_DIR/initramfs-work/initrd-ubuntu-fugu.cpio.gz"

echo "=== [1/5] Waiting for Nexus Player in fastboot mode ==="
"$FASTBOOT" devices
"$FASTBOOT" boot "$RESCUE_IMG"

echo "=== [2/5] Waiting ~30s for RAM-rescue boot into Ubuntu 26.04 LTS (Micro-USB SSH) ==="
for i in $(seq 1 40); do
  if ifconfig en9 >/dev/null 2>&1; then
    if python3 -c '
import pty, os, select, time, sys
cmd = ["ssh", "-B", "en9", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null", "-o", "ConnectTimeout=3", "fugu@169.254.77.2", "uname -a"]
pid, fd = pty.fork()
if pid == 0: os.execvp(cmd[0], cmd)
out = b""; sent = False; end = time.time() + 6
while time.time() < end:
    r, _, _ = select.select([fd], [], [], 0.3)
    if r:
        try:
            c = os.read(fd, 4096)
            if not c: break
            out += c
            if not sent and b"password:" in out.lower():
                os.write(fd, b"fugu\n"); sent = True
        except OSError: break
os.close(fd); _, st = os.waitpid(pid, 0)
sys.exit(0 if b"6.18.67-fugu" in out else 1)
' 2>/dev/null; then
      echo "Connected over Micro-USB SSH!"
      break
    fi
  fi
  sleep 2
done

echo "=== [3/5] Installing fixed #16 linux-image-6.18.67-fugu .deb & standalone U-Boot image ==="
STANDALONE_BYTES=$(stat -f%z "$STANDALONE_IMG")
STANDALONE_SHA=$(shasum -a 256 "$STANDALONE_IMG" | awk '{print $1}')
echo "Expected fugu-uboot-standalone.img SHA256: $STANDALONE_SHA ($STANDALONE_BYTES bytes)"

python3 - "$DEB_TAR" "$INITRD_IMG" "$STANDALONE_IMG" "$STANDALONE_BYTES" "$ROOT_DIR/linux-image-6.18.67-fugu_6.18.67-1_amd64.deb" << 'PYEOF'
import pty, os, select, time, sys

deb_tar, initrd_img, standalone_img, standalone_bytes, out_deb = sys.argv[1:6]

def run_pty(cmd, timeout=120):
    pid, fd = pty.fork()
    if pid == 0:
        os.execvp(cmd[0], cmd)
    out = b""
    sent = False
    end = time.time() + timeout
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.5)
        if r:
            try:
                c = os.read(fd, 4096)
                if not c:
                    break
                out += c
                if not sent and b"password:" in out.lower():
                    os.write(fd, b"fugu\n")
                    sent = True
            except OSError:
                break
    os.close(fd)
    _, st = os.waitpid(pid, 0)
    print(out.decode("utf-8", "replace"))
    if os.WEXITSTATUS(st) != 0:
        sys.exit(os.WEXITSTATUS(st))

run_pty(["scp", "-o", "BindInterface=en9", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
         deb_tar, initrd_img, standalone_img, "fugu@169.254.77.2:/tmp/"])

remote_install = f"""
echo fugu | sudo -S sh -c '
set -e
rm -rf /tmp/deb-build
mkdir -p /tmp/deb-build
tar --no-same-owner -xzf /tmp/linux-image-6.18.67-fugu_6.18.67-1_amd64.tar.gz -C /tmp/deb-build
find /tmp/deb-build -name "._*" -delete
chmod 0755 /tmp/deb-build/linux-image-6.18.67-fugu_6.18.67-1_amd64/DEBIAN /tmp/deb-build/linux-image-6.18.67-fugu_6.18.67-1_amd64/DEBIAN/postinst
dpkg-deb -Zgzip --build --root-owner-group /tmp/deb-build/linux-image-6.18.67-fugu_6.18.67-1_amd64 /tmp/linux-image-6.18.67-fugu_6.18.67-1_amd64.deb
dpkg -i /tmp/linux-image-6.18.67-fugu_6.18.67-1_amd64.deb
cp -f /tmp/initrd-ubuntu-fugu.cpio.gz /boot/initrd.img.new
sync
mv -f /boot/initrd.img.new /boot/initrd.img
dd if=/tmp/fugu-uboot-standalone.img of=/dev/mmcblk0p1 bs=4096 conv=fsync
sync

# Install persistent-DRAM U-Boot bootguard clear service on successful boot
cat > /etc/systemd/system/fugu-bootguard-clear.service << "EOF"
[Unit]
Description=Clear Nexus Player U-Boot DRAM Watchdog Bootguard Flag
After=multi-user.target

[Service]
Type=oneshot
ExecStart=/usr/bin/dd if=/dev/zero of=/dev/mem bs=8 count=1 seek=33554400 conv=notrunc
RemainAfterExit=yes

[Install]
WantedBy=multi-user.target
EOF
systemctl daemon-reload
systemctl enable --now fugu-bootguard-clear.service || true

sha256sum /boot/vmlinuz /boot/initrd.img
head -c {standalone_bytes} /dev/mmcblk0p1 | sha256sum
'
"""
run_pty(["ssh", "-B", "en9", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
         "fugu@169.254.77.2", remote_install])

run_pty(["scp", "-o", "BindInterface=en9", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
         "fugu@169.254.77.2:/tmp/linux-image-6.18.67-fugu_6.18.67-1_amd64.deb", out_deb])
PYEOF

echo "=== [4/5] Testing hands-free unattended reboot from eMMC ==="
python3 -c '
import pty, os, select, time
cmd = ["ssh", "-B", "en9", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null", "fugu@169.254.77.2",
       "echo fugu | sudo -S sh -c \"rm -rf /tmp/deb-build /tmp/*.tar.gz /tmp/fugu-uboot* /tmp/initrd* && echo pci > /sys/kernel/reboot/type && sync && nohup reboot >/dev/null 2>&1 &\""]
pid, fd = pty.fork()
if pid == 0: os.execvp(cmd[0], cmd)
out = b""; sent = False; end = time.time() + 10
while time.time() < end:
    r, _, _ = select.select([fd], [], [], 0.3)
    if r:
        try:
            c = os.read(fd, 4096)
            if not c: break
            out += c
            if not sent and b"password:" in out.lower():
                os.write(fd, b"fugu\n"); sent = True
        except OSError: break
os.close(fd); os.waitpid(pid, 0)
'
sleep 32

echo "=== [5/5] Running post-reboot ACPI (fwts/iasl) and hardware validation suite ==="
python3 - << 'PYEOF'
import pty, os, select, time

suite = """
echo fugu | sudo -S sh -c '
echo "=== UNAME & UPTIME ==="
uname -a
uptime
echo "=== DMESG WARNING/ERROR AUDIT ==="
dmesg --level=emerg,alert,crit,err,warn
echo "=== FWTS ACPI COMPLIANCE SUITE ==="
rm -rf /tmp/acpi-post && mkdir -p /tmp/acpi-post
cp /sys/firmware/acpi/tables/{APIC,CSRT,DSDT,FACP,FACS,MCFG,SPCR} /tmp/acpi-post/
(cd /tmp/acpi-post && iasl -d DSDT >/dev/null 2>&1 && iasl -va DSDT.dsl 2>&1 | tail -n 5)
fwts acpitables checksum fadt madt mcfg spcr xsdt method -r /tmp/acpi-post/fwts.log >/dev/null 2>&1 || true
tail -n 25 /tmp/acpi-post/fwts.log
echo "=== INTEL_PSTATE & CORETEMP IDLE ==="
head -n 1 /sys/devices/system/cpu/cpu0/cpufreq/{scaling_driver,scaling_governor,cpuinfo_min_freq,cpuinfo_max_freq,scaling_cur_freq}
grep . /sys/class/hwmon/hwmon*/{name,temp*_label,temp*_input} 2>/dev/null || true
echo "=== 4-CORE STRESS-NG + PEAK P-STATE & THERMAL ==="
(sleep 3; echo "--- Under Load ---"; grep . /sys/devices/system/cpu/cpu*/cpufreq/scaling_cur_freq; rdmsr -a 0x198; grep . /sys/class/hwmon/hwmon*/temp*_input 2>/dev/null) &
stress-ng --cpu 4 --vm 2 --vm-bytes 192M --timeout 12s --metrics-brief 2>&1
wait
echo "=== LOADABLE KERNEL MODULES ==="
for m in kvm_intel wireguard nf_tables tun bnep exfat fuse overlay usb_storage; do
  modprobe $m && echo "modprobe $m: OK" || echo "modprobe $m: FAIL"
done
ls -l /dev/kvm
systemctl restart bluetooth.service || true
hciconfig -a
bluetoothctl --timeout 5 scan on || true
echo "=== AES-NI & eMMC BENCHMARK ==="
openssl speed -elapsed -seconds 2 -evp aes-128-gcm 2>&1 | tail -n 5
hdparm -tT /dev/mmcblk0
echo "=== INTERRUPT ERROR CHECK ==="
grep -E "ERR:|MIS:" /proc/interrupts
rm -rf /tmp/acpi-post
'
"""
cmd = ["ssh", "-B", "en9", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null", "fugu@169.254.77.2", suite]
pid, fd = pty.fork()
if pid == 0: os.execvp(cmd[0], cmd)
out = b""; sent = False; end = time.time() + 120
while time.time() < end:
    r, _, _ = select.select([fd], [], [], 0.5)
    if r:
        try:
            c = os.read(fd, 4096)
            if not c: break
            out += c
            if not sent and b"password:" in out.lower():
                os.write(fd, b"fugu\n"); sent = True
        except OSError: break
os.close(fd); os.waitpid(pid, 0)
print(out.decode("utf-8", "replace"))
PYEOF
