import sys
#!/usr/bin/env python3
import os
import struct

TABLES_DIR = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "device-dump/sfi-tables/tables")

def parse_header(data):
    sig, length, rev, csum, oem_id, oem_tbl = struct.unpack("<4sIBB6s8s", data[:24])
    return {
        "sig": sig.decode("ascii", errors="replace"),
        "len": length,
        "rev": rev,
        "csum": csum,
        "oem_id": oem_id.decode("ascii", errors="replace").rstrip("\x00 "),
        "oem_tbl": oem_tbl.decode("ascii", errors="replace").rstrip("\x00 "),
        "payload": data[24:length],
    }

SFI_MEM_TYPES = {
    0: "SFI_MEM_RESERVED",
    1: "SFI_LOADER_CODE",
    2: "SFI_LOADER_DATA",
    3: "SFI_BOOT_SERVICE_CODE",
    4: "SFI_BOOT_SERVICE_DATA",
    5: "SFI_RUNTIME_SERVICE_CODE",
    6: "SFI_RUNTIME_SERVICE_DATA",
    7: "SFI_MEM_CONV (RAM)",
    8: "SFI_MEM_UNUSABLE",
    9: "SFI_ACPI_RECLAIM",
    10: "SFI_ACPI_NVS",
    11: "SFI_MEM_MMIO",
    12: "SFI_MEM_IOPORT",
    13: "SFI_PAL_CODE",
}

SFI_DEV_TYPES = {
    0: "SD",
    1: "SPI",
    2: "I2C",
    3: "UART",
    4: "HSI",
    5: "IPC",
    6: "MDM",
}

for name in sorted(os.listdir(TABLES_DIR)):
    path = os.path.join(TABLES_DIR, name)
    if not os.path.isfile(path):
        continue
    with open(path, "rb") as f:
        data = f.read()
    print(f"================ {name} ({len(data)} bytes) ================")
    if len(data) < 24:
        print(data.hex())
        continue
    hdr = parse_header(data)
    print(f"Header: sig={hdr['sig']!r} len={hdr['len']} rev={hdr['rev']} oem_id={hdr['oem_id']!r} oem_tbl={hdr['oem_tbl']!r}")
    p = hdr["payload"]

    if name == "SYST":
        for i in range(0, len(p), 8):
            addr, = struct.unpack("<Q", p[i:i+8])
            print(f"  entry[{i//8}]: {addr:#010x}")
    elif name == "CPUS":
        for i in range(0, len(p), 4):
            apic_id, = struct.unpack("<I", p[i:i+4])
            print(f"  cpu[{i//4}]: lapic_id={apic_id:#x}")
    elif name == "APIC":
        for i in range(0, len(p), 8):
            addr, = struct.unpack("<Q", p[i:i+8])
            print(f"  ioapic[{i//8}]: phys={addr:#010x}")
    elif name == "MCFG":
        # ACPI MCFG header is 36 bytes + 8 reserved bytes = 44 bytes, then 16-byte entries
        mcfg_p = data[44:hdr["len"]]
        for i in range(0, len(mcfg_p) // 16 * 16, 16):
            addr, seg, sb, eb, _ = struct.unpack("<QHBB4s", mcfg_p[i:i+16])
            print(f"  mmconfig[{i//16}]: base={addr:#010x} seg={seg} start_bus={sb} end_bus={eb}")
    elif name == "MMAP":
        # struct sfi_mem_entry: u32 type; u64 phys_start; u64 virt_start; u64 pages; u64 attrib; (36 bytes? Let's check packing!)
        # Note: in SFI spec, sfi_mem_entry is packed: u32 type (4) + u64 phys (8) + u64 virt (8) + u64 pages (8) + u64 attrib (8) = 36 bytes!
        # Let's check (600 - 24) = 576; 576 / 36 = 16.0 entries!! Exact!
        esz = 36
        for i in range(0, len(p) // esz * esz, esz):
            mtype, phys, virt, pages, attr = struct.unpack("<IQQQQ", p[i:i+esz])
            end = phys + (pages << 12) - 1 if pages else phys
            tname = SFI_MEM_TYPES.get(mtype, f"TYPE_{mtype}")
            print(f"  [{i//esz:02d}] {phys:#010x} - {end:#010x} ({(pages<<12)/1024/1024:7.2f} MiB) type={tname} attr={attr:#x}")
    elif name == "GPIO":
        # struct sfi_gpio_table_entry: char controller_name[16]; u16 pin_no; char pin_name[16]; = 34 bytes!
        esz = 34
        print(f"  (payload={len(p)} bytes -> {len(p)/esz:.2f} entries)")
        for i in range(0, len(p) // esz * esz, esz):
            ctrl, pin, pname = struct.unpack("<16sH16s", p[i:i+esz])
            ctrl = ctrl.split(b"\x00")[0].decode("ascii", errors="replace")
            pname = pname.split(b"\x00")[0].decode("ascii", errors="replace")
            print(f"  [{i//esz:02d}] pin={pin:3d}  ctrl={ctrl:<16} name={pname}")
    elif name == "DEVS":
        # struct sfi_device_table_entry: u8 type; u8 host_num; u16 addr; u8 irq; u32 max_freq; char name[16]; = 25 bytes packed!
        esz = 25
        print(f"  (payload={len(p)} bytes -> {len(p)/esz:.2f} entries)")
        for i in range(0, len(p) // esz * esz, esz):
            dtype, host, addr, irq, freq, dname = struct.unpack("<BBHB I 16s".replace(" ", ""), p[i:i+esz])
            dname = dname.split(b"\x00")[0].decode("ascii", errors="replace")
            tname = SFI_DEV_TYPES.get(dtype, f"TYPE_{dtype}")
            print(f"  [{i//esz:02d}] type={tname:<4} bus={host:2d} addr={addr:#06x} irq={irq:3d} max_freq={freq:9d} name={dname}")
    elif name == "XSDT":
        # ACPI XSDT header is 36 bytes! Let's print full hex + ascii + 64-bit pointers after offset 36
        hdr_acpi = data[:36]
        print("  raw hex:", data.hex())
        print("  ascii:  ", "".join(chr(b) if 32 <= b < 127 else "." for b in data))
        for i in range(36, len(data), 8):
            if i + 8 <= len(data):
                ptr, = struct.unpack("<Q", data[i:i+8])
                print(f"  acpi_tbl_ptr[{(i-36)//8}]: {ptr:#018x}")
    else:
        print("  raw hex:", p.hex())
        print("  ascii:  ", "".join(chr(b) if 32 <= b < 127 else "." for b in p))
