#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only OR MIT
"""
meta_ldr.py - Open-source PowerVR Rogue META LDR firmware inspector & packer.

Supports:
  1. Inspecting existing META .ldr / drm/imagination .fw images:
       ./meta_ldr.py inspect path/to/firmware.ldr
  2. Packing a bare-metal metag ELF (EM_METAG = 174) into a standard META .ldr
     image (and optionally a mainline Linux drm/imagination v3 .fw container):
       ./meta_ldr.py pack --elf open-rogue-fw.elf -o open-rogue-fw.ldr \
         --sp 0x3888d000 --bvnc 1.72.4.12 --drm-fw rogue_1.72.4.12_v1.fw
"""

import argparse
import os
import struct
import sys
from typing import List, Tuple

EM_METAG = 174
PT_LOAD = 1

LDR_DEV_ID = 0x01AA5500

CMD_LOADMEM = 0x0000
CMD_LOADCORE = 0x0001
CMD_LOADMMREG = 0x0002
CMD_START_THREADS = 0x0003
CMD_ZEROMEM = 0x0004
CMD_CONFIG = 0x0005
CMD_COMMENT = 0x0010

CFG_PAUSE = 0
CFG_READ = 1
CFG_WRITE = 2
CFG_MEMSET = 3
CFG_MEMCHECK = 4

CMD_NAMES = {
    CMD_LOADMEM: "LOADMEM",
    CMD_LOADCORE: "LOADCORE",
    CMD_LOADMMREG: "LOADMMREG",
    CMD_START_THREADS: "START_THREADS",
    CMD_ZEROMEM: "ZEROMEM",
    CMD_CONFIG: "CONFIG",
}

# Standard Rogue META segment defaults (matching both DDK & Linux drm/imagination)
META_CODE_BASE = 0x40000000
META_CODE_ALLOC_SIZE = 0x31000
META_DATA_BASE = 0x38880000
META_DATA_ALLOC_SIZE = 0x17000

# Linux drm/imagination pvr_fw_info.h constants
FW_BLOCK_SIZE = 4096
PVR_FW_INFO_VERSION = 3
PVR_FW_FLAGS_OPEN_SOURCE = 1 << 0
SECTION_META_CODE = 0
SECTION_META_PRIVATE_DATA = 1
TYPE_FW_CODE = 1
TYPE_FW_DATA = 2


def align_up(val: int, align: int) -> int:
    return (val + align - 1) & ~(align - 1)


def crc16_ibm(data: bytes, init: int = 0x0000) -> int:
    crc = init
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 1:
                crc = ((crc >> 1) ^ 0xA001) & 0xFFFF
            else:
                crc = (crc >> 1) & 0xFFFF
    return crc


def pack_bvnc(bvnc_str: str) -> int:
    parts = [int(x) for x in bvnc_str.split(".")]
    if len(parts) != 4:
        raise ValueError(f"Invalid BVNC '{bvnc_str}', expected B.V.N.C (e.g. 1.72.4.12)")
    b, v, n, c = parts
    return ((b & 0xFFFF) << 48) | ((v & 0xFFFF) << 32) | ((n & 0xFFFF) << 16) | (c & 0xFFFF)


def unpack_bvnc(val: int) -> str:
    return f"{(val >> 48) & 0xFFFF}.{(val >> 32) & 0xFFFF}.{(val >> 16) & 0xFFFF}.{val & 0xFFFF}"


def inspect_ldr(path: str) -> None:
    fw = open(path, "rb").read()
    print(f"File: {path} ({len(fw)} bytes / 0x{len(fw):x})")

    if len(fw) < 16:
        raise SystemExit("File too small for META LDR header")

    dev_id, sl_code, sl_data, pc_ctrl, crc = struct.unpack_from("<IIIHH", fw, 0)
    print(
        f"LDR Header: dev_id=0x{dev_id:08x} sl_code=0x{sl_code:08x} "
        f"sl_data=0x{sl_data:08x} pc_ctrl=0x{pc_ctrl:04x} crc=0x{crc:04x}"
    )

    off = sl_data
    idx = 0
    while off not in (0, 0xFFFFFFFF) and off + 8 <= len(fw):
        cmd, length, nxt = struct.unpack_from("<HHI", fw, off)
        payload = fw[off + 8 : off + length - 2]
        if cmd & CMD_COMMENT:
            l2_off = struct.unpack_from("<I", payload)[0] if len(payload) >= 4 else 0
            txt = ""
            if 0 < l2_off < len(fw):
                _, l2_len = struct.unpack_from("<HH", fw, l2_off)
                txt = fw[l2_off + 4 : l2_off + l2_len - 2].decode("latin1", errors="replace").strip("\x00")
            print(f"  [{idx:02d}] @0x{off:06x} COMMENT        '{txt}'")
        else:
            cid = cmd & 0x000F
            cname = CMD_NAMES.get(cid, f"CMD_{cid}")
            words = struct.unpack_from(f"<{len(payload)//4}I", payload)
            detail = ""
            if cid == CMD_LOADMEM and len(words) >= 2:
                dst, l2_off = words[0], words[1]
                _, l2_len = struct.unpack_from("<HH", fw, l2_off)
                detail = f"dst=0x{dst:08x} size=0x{l2_len - 6:x} ({l2_len - 6}) l2_off=0x{l2_off:06x}"
            elif cid == CMD_ZEROMEM and len(words) >= 2:
                detail = f"dst=0x{words[0]:08x} size=0x{words[1]:x} ({words[1]})"
            elif cid == CMD_CONFIG and len(words) >= 1:
                l2_off = words[0]
                _, l2_len = struct.unpack_from("<HH", fw, l2_off)
                detail = f"l2_off=0x{l2_off:06x} ({l2_len - 6} bytes)"
                c_off = l2_off + 4
                c_end = l2_off + l2_len - 2
                while c_off + 12 <= c_end:
                    ctype, r_addr, r_val = struct.unpack_from("<III", fw, c_off)
                    detail += f"\n       CFG[{ctype}] [0x{r_addr:08x}] = 0x{r_val:08x}"
                    c_off += 12
            elif cid == CMD_START_THREADS and len(words) >= 1:
                l2_off = words[0]
                _, l2_len = struct.unpack_from("<HH", fw, l2_off)
                st = struct.unpack_from(f"<{(l2_len - 6)//4}I", fw, l2_off + 4)
                detail = f"thread_args={[hex(x) for x in st]}"
            print(f"  [{idx:02d}] @0x{off:06x} {cname:<14} next=0x{nxt:08x} {detail}")
        off = nxt
        idx += 1

    # Check for mainline Linux drm/imagination v3 trailer at EOF - 4096
    if len(fw) >= FW_BLOCK_SIZE and (len(fw) % FW_BLOCK_SIZE) == 0:
        hdr_off = len(fw) - FW_BLOCK_SIZE
        (
            info_ver,
            hdr_len,
            entry_num,
            entry_sz,
            bvnc_packed,
            fw_pg_sz,
            flags,
            ver_maj,
            ver_min,
            ver_bld,
            dev_info_sz,
            _,
        ) = struct.unpack_from("<IIIIQIIHHIII", fw, hdr_off)
        if info_ver == PVR_FW_INFO_VERSION and hdr_len == 48:
            print(
                f"\ndrm/imagination FW Info v{info_ver}: BVNC={unpack_bvnc(bvnc_packed)} "
                f"ver={ver_maj}.{ver_min}.{ver_bld} flags=0x{flags:x} entries={entry_num}"
            )
            e_off = hdr_off + hdr_len
            for i in range(entry_num):
                sid, stype, base, max_sz, alloc_sz, alloc_off = struct.unpack_from("<IIIIII", fw, e_off + i * 24)
                print(
                    f"  Layout[{i}]: id={sid} type={stype} base=0x{base:08x} "
                    f"alloc=0x{alloc_sz:x} max=0x{max_sz:x} off=0x{alloc_off:x}"
                )


def parse_elf32_segments(elf_bytes: bytes) -> Tuple[int, List[Tuple[int, int, bytes]]]:
    if elf_bytes[:4] != b"\x7fELF" or elf_bytes[4] != 1 or elf_bytes[5] != 1:
        raise ValueError("Expected 32-bit little-endian ELF")
    e_machine = struct.unpack_from("<H", elf_bytes, 18)[0]
    if e_machine != EM_METAG:
        raise ValueError(f"Expected EM_METAG ({EM_METAG}), got e_machine={e_machine}")

    e_entry, e_phoff, _, _, _, e_phentsize, e_phnum = struct.unpack_from("<IIIIHHH", elf_bytes, 24)
    segments: List[Tuple[int, int, bytes]] = []
    for i in range(e_phnum):
        ph_off = e_phoff + i * e_phentsize
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, _ = struct.unpack_from(
            "<IIIIIIII", elf_bytes, ph_off
        )
        if p_type != PT_LOAD or p_memsz == 0:
            continue
        load_addr = p_paddr if p_paddr != 0 else p_vaddr
        data = elf_bytes[p_offset : p_offset + p_filesz]
        segments.append((load_addr, p_memsz, data))

    segments.sort(key=lambda s: s[0])
    return e_entry, segments


def make_l2_block(tag: int, payload: bytes) -> bytes:
    if len(payload) % 4 != 0:
        payload += b"\x00" * (4 - (len(payload) % 4))
    length = 4 + len(payload) + 2
    hdr_and_data = struct.pack("<HH", tag, length) + payload
    crc = crc16_ibm(hdr_and_data)
    return hdr_and_data + struct.pack("<H", crc)


def pack_ldr(
    elf_path: str,
    out_ldr: str,
    sp_addr: int,
    minim: bool = False,
    drm_fw_path: str = "",
    bvnc: str = "1.72.4.12",
) -> None:
    elf_bytes = open(elf_path, "rb").read()
    entry_pc, segments = parse_elf32_segments(elf_bytes)

    # Minimal 32-bit META2 secondary loader stub at offset 0x10 (for LDR format completeness)
    sl_stub = struct.pack(
        "<IIII",
        0xA0FFFFFE,  # NOP
        0x0318241D,  # MOVT D1Ar1, #0x0483
        0x03180180,  # ADD  D1Ar1, D1Ar1, #0x30
        0xA0000000,  # B    self
    )
    sl_code_off = 0x10
    sl_data_off = align_up(sl_code_off + len(sl_stub), 16)

    # Build abstract L1 operations first: (cmd, args_tuple, optional_l2_payload_bytes)
    ops: List[Tuple[int, Tuple[int, ...], bytes]] = []

    # 1. Initial META interrupt/trigger config block
    init_cfg = struct.pack(
        "<IIIIIIIIIIIIIII",
        CFG_WRITE, 0x04830080, 0x078000E3,
        CFG_WRITE, 0x04800070, 0x0000F0F0,
        CFG_WRITE, 0x04801070, 0x0000F0F0,
        CFG_WRITE, 0x04802070, 0x0000F0F0,
        CFG_WRITE, 0x04803070, 0x0000F0F0,
    )
    ops.append((CMD_CONFIG, (), init_cfg))

    # 2. Comment identifying open-rogue-fw
    ops.append((CMD_COMMENT, (), b"open-rogue-fw (clean-room GPLv2/MIT META2 firmware)\x00"))

    # 3. Emit LOADMEM (max 0xFF8 bytes per chunk, matching Imagination LDR convention) + ZEROMEM
    MAX_CHUNK = 0xFF8
    for base_addr, memsz, file_data in segments:
        pos = 0
        while pos < len(file_data):
            chunk = file_data[pos : pos + MAX_CHUNK]
            if len(chunk) % 4 != 0:
                chunk += b"\x00" * (4 - (len(chunk) % 4))
            ops.append((CMD_LOADMEM, (base_addr + pos,), chunk))
            pos += len(chunk)
        if memsz > len(file_data):
            zero_start = base_addr + pos
            if memsz > pos:
                zero_len = align_up(memsz - pos, 4)
                ops.append((CMD_ZEROMEM, (zero_start, zero_len), b""))

    # 4. Final META config block: explicitly set TXPRIVEXT (0 = standard 32-bit META2 ISA, 0x80 = MiniM)
    privext_val = 0x00000080 if minim else 0x00000000
    final_cfg = struct.pack(
        "<IIIIII",
        CFG_WRITE, 0x04830038, 0x00000001,
        CFG_WRITE, 0x048000E8, privext_val,
    )
    ops.append((CMD_CONFIG, (), final_cfg))

    # 5. START_THREADS block: [thread_id=0, sp=sp_addr, pc=entry_pc, arg=0]
    start_payload = struct.pack("<IIII", 0, sp_addr, entry_pc, 0)
    ops.append((CMD_START_THREADS, (), start_payload))

    # Layout L1 table starting at sl_data_off, followed by L2 data blocks
    l1_offsets: List[int] = []
    cur = sl_data_off
    for cmd, args, l2_payload in ops:
        l1_offsets.append(cur)
        # L1 block = 2B cmd + 2B len + 4B next + N*4B cmd_data + 2B pad/crc (multiple of 4)
        n_words = len(args) + (1 if (l2_payload or cmd == CMD_COMMENT) else 0)
        l1_len = align_up(8 + n_words * 4 + 2, 4)
        cur += l1_len

    l2_start = align_up(cur, 16)
    l2_blob = bytearray()
    l2_offsets: List[int] = []
    tag_counter = 0x0100
    for cmd, args, l2_payload in ops:
        if l2_payload or cmd == CMD_COMMENT:
            off = l2_start + len(l2_blob)
            l2_offsets.append(off)
            blk = make_l2_block(tag_counter, l2_payload)
            l2_blob.extend(blk)
            if len(l2_blob) % 4 != 0:
                l2_blob.extend(b"\x00" * (4 - (len(l2_blob) % 4)))
            tag_counter += 1
        else:
            l2_offsets.append(0)

    # Assemble L1 stream
    l1_blob = bytearray()
    for i, (cmd, args, l2_payload) in enumerate(ops):
        nxt = l1_offsets[i + 1] if (i + 1) < len(ops) else 0xFFFFFFFF
        cmd_words = list(args)
        if l2_payload or cmd == CMD_COMMENT:
            cmd_words.append(l2_offsets[i])
        raw_len = 8 + len(cmd_words) * 4 + 2
        padded_len = align_up(raw_len, 4)
        body = struct.pack("<HHI", cmd, padded_len, nxt)
        for w in cmd_words:
            body += struct.pack("<I", w)
        if padded_len > raw_len:
            body += b"\x00" * (padded_len - raw_len)
        crc = crc16_ibm(body)
        l1_blob.extend(body + struct.pack("<H", crc))

    # Assemble full LDR image
    out = bytearray(l2_start + len(l2_blob))
    hdr_no_crc = struct.pack("<IIIH", LDR_DEV_ID, sl_code_off, sl_data_off, 0)
    hdr = hdr_no_crc + struct.pack("<H", crc16_ibm(hdr_no_crc))
    out[0:16] = hdr
    out[sl_code_off : sl_code_off + len(sl_stub)] = sl_stub
    out[sl_data_off : sl_data_off + len(l1_blob)] = l1_blob
    out[l2_start : l2_start + len(l2_blob)] = l2_blob

    os.makedirs(os.path.dirname(os.path.abspath(out_ldr)), exist_ok=True)
    with open(out_ldr, "wb") as f:
        f.write(out)
    print(f"Wrote META LDR image: {out_ldr} ({len(out)} bytes, entry=0x{entry_pc:08x}, sp=0x{sp_addr:08x})")

    if drm_fw_path:
        # Append 4K-aligned device_info + pvr_fw_info_header (v3) + layout table for Linux drm/imagination
        ldr_padded = bytearray(out)
        dev_info = struct.pack("<QQQQ", 1, 1, 1, 0) + struct.pack("<QQQ", 0, 0, 0)
        total_pre_hdr = align_up(len(ldr_padded) + len(dev_info), FW_BLOCK_SIZE)
        ldr_padded.extend(b"\x00" * (total_pre_hdr - len(dev_info) - len(ldr_padded)))
        ldr_padded.extend(dev_info)

        trailer = bytearray(FW_BLOCK_SIZE)
        layout_entries = [
            # (id, type, base_addr, max_size, alloc_size, alloc_offset)
            (SECTION_META_CODE, TYPE_FW_CODE, META_CODE_BASE, META_CODE_ALLOC_SIZE, META_CODE_ALLOC_SIZE, 0),
            (SECTION_META_PRIVATE_DATA, TYPE_FW_DATA, META_DATA_BASE, META_DATA_ALLOC_SIZE, META_DATA_ALLOC_SIZE, 0),
        ]
        fw_hdr = struct.pack(
            "<IIIIQIIHHIII",
            PVR_FW_INFO_VERSION,
            48,
            len(layout_entries),
            24,
            pack_bvnc(bvnc),
            4096,
            PVR_FW_FLAGS_OPEN_SOURCE,
            1,
            0,
            1,
            len(dev_info),
            0,
        )
        trailer[0:48] = fw_hdr
        for idx_e, entry in enumerate(layout_entries):
            off_e = 48 + idx_e * 24
            trailer[off_e : off_e + 24] = struct.pack("<IIIIII", *entry)

        full_fw = ldr_padded + trailer
        os.makedirs(os.path.dirname(os.path.abspath(drm_fw_path)), exist_ok=True)
        with open(drm_fw_path, "wb") as f:
            f.write(full_fw)
        print(f"Wrote drm/imagination v3 FW image: {drm_fw_path} ({len(full_fw)} bytes, BVNC={bvnc})")


def main() -> None:
    ap = argparse.ArgumentParser(description="PowerVR Rogue META LDR inspector & packer")
    sub = ap.add_subparsers(dest="subcmd", required=True)

    p_ins = sub.add_parser("inspect", help="Inspect a META .ldr or drm/imagination .fw file")
    p_ins.add_argument("file", help="Path to .ldr or .fw image")

    p_pack = sub.add_parser("pack", help="Pack a metag ELF into a META .ldr (and optional .fw)")
    p_pack.add_argument("--elf", required=True, help="Input metag ELF binary")
    p_pack.add_argument("-o", "--output", required=True, help="Output .ldr path")
    p_pack.add_argument("--sp", default="0x3888d000", help="Initial Thread 0 stack pointer (hex)")
    p_pack.add_argument("--minim", action="store_true", help="Enable MiniM instruction encoding")
    p_pack.add_argument("--drm-fw", default="", help="Optional output path for Linux drm/imagination v3 .fw")
    p_pack.add_argument("--bvnc", default="1.72.4.12", help="Target BVNC string (default: 1.72.4.12)")

    args = ap.parse_args()
    if args.subcmd == "inspect":
        inspect_ldr(args.file)
    elif args.subcmd == "pack":
        pack_ldr(
            elf_path=args.elf,
            out_ldr=args.output,
            sp_addr=int(args.sp, 0),
            minim=args.minim,
            drm_fw_path=args.drm_fw,
            bvnc=args.bvnc,
        )


if __name__ == "__main__":
    main()
