# U-Boot SFI → ACPI 6.6 Bridge (`fugu`)

## Why an SFI → ACPI Bridge?

Intel Atom Merrifield/Moorefield (Intel MID) platforms shipped with Intel's legacy **SFI (Simple Firmware Interface)** instead of standard x86 ACPI. Mainline Linux **removed SFI support in Linux 5.12** (`arch/x86/platform/sfi/`), leaving Intel MID devices unable to boot modern upstream kernels directly from stock Android bootloaders.

Following the upstream Intel Edison (`tangier`) approach in U-Boot, our `fugu` board port parses Moorefield's SFI memory map (`MMAP`) at boot and constructs a **full, spec-compliant ACPI 6.6 table set** in RAM before jumping to Linux via `zboot`.

---

## Generated ACPI Tables

All 7 tables are generated dynamically by U-Boot (`v2027.01-rc4` + [0001-fugu-sfi-acpi-bridge.patch](../u-boot/patches/0001-fugu-sfi-acpi-bridge.patch)):

| Table | Revision | Source | Purpose on Nexus Player (`fugu`) |
| :--- | :---: | :--- | :--- |
| **`RSDP` / `XSDT`** | `2` / `1` | U-Boot ACPI core | Root pointers at `0x3a548000` (discovered automatically by Linux via `boot_params.acpi_rsdp_addr`) |
| **`FACP` (FADT)** | **`6.6`** (`276 B`) | [0001-fugu-sfi-acpi-bridge.patch](../u-boot/patches/0001-fugu-sfi-acpi-bridge.patch) | `HW_REDUCED_ACPI`, `ACPI_PM_APPLIANCE_PC`, native `RESET_REG` (`IO 0xCF9 = 0x06`) |
| **`FACS`** | `2` | U-Boot ACPI core | Firmware ACPI Control Structure |
| **`APIC` (MADT)** | **`7`** | [0001-fugu-sfi-acpi-bridge.patch](../u-boot/patches/0001-fugu-sfi-acpi-bridge.patch) | 4 enabled Local APICs (`UID 0..3`, hardware APIC IDs `0, 2, 4, 6`) + IO-APIC @ `0xfec00000` |
| **`MCFG`** | `1` | [0001-fugu-sfi-acpi-bridge.patch](../u-boot/patches/0001-fugu-sfi-acpi-bridge.patch) | PCIe ECAM MMCONFIG base `0x3f600000`, segment `0`, bus `00-00` |
| **`CSRT`** | `0` | [0001-fugu-sfi-acpi-bridge.patch](../u-boot/patches/0001-fugu-sfi-acpi-bridge.patch) | DesignWare GDMA (`8086:1497` @ `0xff192000`, GSI `32`, 8 channels) |
| **`SPCR`** | `2` | U-Boot ACPI core | Serial Port Console Redirection (`mmio 0xff010180`) |
| **`DSDT`** | `2` (`2,156 B`) | [dsdt.asl](../u-boot/board/intel/fugu/dsdt.asl) | Complete device tree for CPUs, FLIS pinctrl, PCI0, GPIO, Wi-Fi, Bluetooth, USB, I2C, GDMA, button |

---

## Key `DSDT` Devices (`u-boot/board/intel/fugu/dsdt.asl`)

Every resource, IRQ, and GPIO pin in [dsdt.asl](../u-boot/board/intel/fugu/dsdt.asl) was derived directly from decoding the Nexus Player's live SFI tables (`scripts/decode_sfi.py`):

- **`CPU0..CPU3` (`_HID = "ACPI0007"`, `_UID = 0..3`):** Matches the 4 Local APIC entries in `MADT`, binding Linux's `acpi_processor` driver and clearing all `MADTLAPICUidMismatch` errors in `fwts`.
- **`RTC0` (`PNP0B00`):** Legacy CMOS RTC I/O ports `0x70..0x77`.
- **`FLIS` (`INTC1003`):** Intel Moorefield Family-Level Interface Shim (`0xFF0C0000`, size `0x8000`) binding mainline `pinctrl-moorefield` with UART pin groups.
- **`PCI0` (`PNP0A08` / `PNP0A03`):** Single-bus (`PB00` `0x0000..0x0000`, length `1`, matching `MCFG` to eliminate Linux's `ECAM only partially covers this bridge` firmware info message), reserving `MCFG` (`PDRC`), GPIO BAR1 (`0x000ca940`), SST region (`0x05e00000`), and PCI MMIO (`0x80000000..0xffffffff`).
- **`GPIO` (`00:0c.0`, `8086:1199`):** Tangier/Moorefield 192-pin GPIO controller with a `GeneralPurposeIo` `OperationRegion` exposing `WFD3` (GPIO `96` = `WLAN-enable`).
- **`SDHC` (`00:01.3`, `8086:1492`) + `BRC1`/`BRC2`:** Broadcom `BCM4354` SDIO Wi-Fi host and functions 1 & 2, with `_PS0`/`_PS3` power methods toggling `GPIO.WFD3` (pin `96`) and `_DEP` ordering on `GPIO`.
- **`DWC3` (`00:11.0`, `8086:119e`):** Synopsys DWC3 USB OTG/Gadget controller.
- **`HSU0` (`00:04.1`) → `BTH0` (`_HID = "BCM2E95"`):** Broadcom `BCM4354` Bluetooth serdev on HSUART0 (`115200` initial baud, hardware flow control) with `_DSD` bindings for `host-wakeup-gpios` (pin `185`), `device-wakeup-gpios` (pin `184`), and `shutdown-gpios` (pin `71`).
- **`I2C1` (`00:08.0`) → `CEC0` (`_HID = "ITE8566"`):** DesignWare I2C1 with Moorefield SSCN/FMCN/HSCN timing parameters and child `ITE8566` HDMI-CEC MCU at `0x68` with falling-edge `GpioInt` on pin `55`.
- **`GDMA` (`00:15.0`, `8086:1497`):** DesignWare DMA controller (`0xFF192000`, IRQ `32`).
- **`GKEY` (`PRP0001` → `gpio-keys`) → `BTN0`:** Physical bottom button (GPIO `62`, active-low, `KEY_POWER`).

---

## Formal ACPI Verification (`iasl` & `fwts`)

Audited live on the Nexus Player against `/sys/firmware/acpi/tables/*`:

```text
# iasl -d DSDT && iasl -va DSDT.dsl
ASL Input:     DSDT.dsl -   20177 bytes    151 keywords      0 source lines
AML Output:    DSDT.aml -    2156 bytes     33 opcodes     118 named objects
Compilation successful. 0 Errors, 0 Warnings, 0 Remarks, 4 Optimizations

# fwts acpitables checksum fadt madt mcfg spcr xsdt method
135 passed, 0 failed, 0 warning, 0 aborted, 216 skipped, 1 info only.
```

---

## Other Key U-Boot Patches (`0001-fugu-sfi-acpi-bridge.patch`)

- **SFI `MMAP` DRAM Discovery (`arch/x86/cpu/tangier/sdram.c`):** Parses Moorefield's SFI `MMAP` entries (`0x00000000..0x3f5fffff`, avoiding reserved MMIO holes at `0x04000000` and `0x05c00000`) to hand Linux an exact E820 memory map.
- **1080p HDMI Framebuffer Handoff (`board/intel/fugu/fugu.c`, `arch/x86/lib/zimage.c`):** Populates `screen_info` with `droidboot`'s active `1920x1080x32` linear framebuffer (`0x3f700000`, stride `7680`) so Linux `earlycon=efifb` and `simpledrm` light up the HDMI monitor immediately.
- **SFI `CPUS` Enumeration (`arch/x86/dts/fugu.dts`):** Declares all 4 Atom Z3560 cores (`reg = <0>, <2>, <4>, <6>`) so U-Boot populates all 4 MADT Local APIC entries.
