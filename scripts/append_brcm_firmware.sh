#!/usr/bin/env bash
# Append user-extracted Broadcom BCM4354 Wi-Fi/Bluetooth firmware to the
# prebuilt blob-free initrd-ubuntu-fugu-oss.cpio.gz without needing to
# recompile anything (Linux natively unpacks concatenated cpio.gz initramfs).
#
# Automatically normalizes raw Nexus Player stock Android files (bcmdhd.cal,
# mac.txt, BCM4350C0.hcd) into the exact filenames expected by mainline
# Linux brcmfmac and btbcm.
#
# Usage:
#   ./scripts/append_brcm_firmware.sh <initrd-oss.cpio.gz> <brcm-dir> <out-initrd.img>
set -euo pipefail

if [ "$#" -ne 3 ]; then
  echo "Usage: $0 <initrd-ubuntu-fugu-oss.cpio.gz> <dir-with-brcm-files> <output-initrd.img>" >&2
  exit 1
fi

BASE_INITRD="$1"
BRCM_DIR="$2"
OUT_INITRD="$3"

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

DEST="$TMPDIR/lib/firmware/brcm"
mkdir -p "$DEST"
cp -a "$BRCM_DIR"/* "$DEST/"

# Normalize stock /system/etc/wifi/bcmdhd.cal (+ /factory/wifi/mac.txt) -> brcmfmac4354-sdio*.txt
if [ -f "$DEST/bcmdhd.cal" ] && [ ! -f "$DEST/brcmfmac4354-sdio.txt" ]; then
  cp "$DEST/bcmdhd.cal" "$DEST/brcmfmac4354-sdio.txt"
fi
if [ -f "$DEST/brcmfmac4354-sdio.txt" ]; then
  if [ -f "$DEST/mac.txt" ]; then
    RAW_MAC="$(tr -d '[:space:]:-' < "$DEST/mac.txt" | tr '[:lower:]' '[:upper:]')"
    if [ "${#RAW_MAC}" -eq 12 ]; then
      FMT_MAC="${RAW_MAC:0:2}:${RAW_MAC:2:2}:${RAW_MAC:4:2}:${RAW_MAC:6:2}:${RAW_MAC:8:2}:${RAW_MAC:10:2}"
      sed -i.bak "s/^macaddr=.*/macaddr=${FMT_MAC}/" "$DEST/brcmfmac4354-sdio.txt"
      rm -f "$DEST/brcmfmac4354-sdio.txt.bak"
    fi
  fi
  cp -f "$DEST/brcmfmac4354-sdio.txt" "$DEST/brcmfmac4354-sdio.U-BOOT-FUGUACPI.txt"
fi

# Normalize stock /system/vendor/firmware/BCM4350C0.hcd -> BCM.hcd
if [ -f "$DEST/BCM4350C0.hcd" ] && [ ! -f "$DEST/BCM.hcd" ]; then
  cp "$DEST/BCM4350C0.hcd" "$DEST/BCM.hcd"
fi

# Sync normalized files back into BRCM_DIR so rootfs /lib/firmware/brcm gets them too
cp -a "$DEST"/* "$BRCM_DIR"/

(cd "$TMPDIR" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "$TMPDIR/brcm-overlay.cpio.gz")
cat "$BASE_INITRD" "$TMPDIR/brcm-overlay.cpio.gz" > "$OUT_INITRD"
ls -lh "$OUT_INITRD"
