#!/usr/bin/env python3
"""
Pack an AOSP v0 boot.img specifically for ASUS/Google Nexus Player (fugu).
Supports placing U-Boot either in `second` (at 0x10f00000, jumped to directly by droidboot)
with Linux bzImage in `kernel` (0x10008000) and initramfs in `ramdisk` (0x11000000),
or using stock `bootstub.bin` in `second` with a bzImage payload in `kernel`.
"""
import argparse
import hashlib
import struct

PAGE_SIZE = 2048

def pad_page(data: bytes, page_size: int = PAGE_SIZE) -> bytes:
    rem = len(data) % page_size
    return data if rem == 0 else data + b"\x00" * (page_size - rem)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", required=True, help="Path to kernel (or dummy file)")
    ap.add_argument("--ramdisk", default=None, help="Path to ramdisk/initramfs")
    ap.add_argument("--second", required=True, help="Path to 2ndstage bootloader (u-boot.bin or bootstub.bin)")
    ap.add_argument("--cmdline", default="", help="Kernel command line (max 511 chars)")
    ap.add_argument("--kernel-addr", type=lambda x: int(x, 0), default=0x10008000)
    ap.add_argument("--ramdisk-addr", type=lambda x: int(x, 0), default=0x11000000)
    ap.add_argument("--second-addr", type=lambda x: int(x, 0), default=0x10F00000)
    ap.add_argument("--tags-addr", type=lambda x: int(x, 0), default=0x10000100)
    ap.add_argument("-o", "--output", required=True, help="Output boot.img path")
    args = ap.parse_args()

    kernel = open(args.kernel, "rb").read() if args.kernel else b""
    ramdisk = open(args.ramdisk, "rb").read() if args.ramdisk else b""
    second = open(args.second, "rb").read() if args.second else b""

    if args.second_addr + len(second) > args.ramdisk_addr and len(ramdisk) > 0:
        raise ValueError(
            f"second ({len(second):#x} @ {args.second_addr:#x}) overlaps ramdisk @ {args.ramdisk_addr:#x}! "
            f"Pass a higher --ramdisk-addr (e.g. 0x11200000)."
        )

    sha = hashlib.sha1()
    sha.update(kernel)
    sha.update(struct.pack("<I", len(kernel)))
    sha.update(ramdisk)
    sha.update(struct.pack("<I", len(ramdisk)))
    sha.update(second)
    sha.update(struct.pack("<I", len(second)))
    img_id = sha.digest() + b"\x00" * 12

    cmd_bytes = args.cmdline.encode("ascii")
    if len(cmd_bytes) >= 512:
        raise ValueError("cmdline must be < 512 bytes")

    hdr = struct.pack(
        "<8s10I16s512s32s1024s",
        b"ANDROID!",
        len(kernel),
        args.kernel_addr,
        len(ramdisk),
        args.ramdisk_addr,
        len(second),
        args.second_addr,
        args.tags_addr,
        PAGE_SIZE,
        0,
        0,
        b"",
        cmd_bytes,
        img_id,
        b"",
    )
    assert len(hdr) <= PAGE_SIZE
    hdr_padded = pad_page(hdr)

    with open(args.output, "wb") as f:
        f.write(hdr_padded)
        if kernel:
            f.write(pad_page(kernel))
        if ramdisk:
            f.write(pad_page(ramdisk))
        if second:
            f.write(pad_page(second))

    print(
        f"Wrote {args.output}: kernel={len(kernel):#x}@{args.kernel_addr:#x} "
        f"ramdisk={len(ramdisk):#x}@{args.ramdisk_addr:#x} "
        f"second={len(second):#x}@{args.second_addr:#x}"
    )

if __name__ == "__main__":
    main()
