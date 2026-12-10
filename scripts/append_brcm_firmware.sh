#!/usr/bin/env bash
# Append user-extracted Broadcom BCM4354 Wi-Fi/Bluetooth firmware to the
# prebuilt blob-free initrd-ubuntu-fugu-oss.cpio.gz without needing to
# recompile anything (Linux natively unpacks concatenated cpio.gz initramfs).
#
# Usage:
#   ./scripts/append_brcm_firmware.sh <initrd-oss.cpio.gz> <brcm-dir> <out-initrd.img>
#
# Example:
#   ./scripts/append_brcm_firmware.sh initrd-ubuntu-fugu-oss.cpio.gz ./my-brcm-fw ./initrd.img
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

mkdir -p "$TMPDIR/lib/firmware/brcm"
cp -a "$BRCM_DIR"/* "$TMPDIR/lib/firmware/brcm/"

(cd "$TMPDIR" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "$TMPDIR/brcm-overlay.cpio.gz")
cat "$BASE_INITRD" "$TMPDIR/brcm-overlay.cpio.gz" > "$OUT_INITRD"
ls -lh "$OUT_INITRD"
