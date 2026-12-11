# Ubuntu 26.04 (`linux-source-7.0.0`) Moorefield Kernel Patches

All kernel modifications live in a single unified patch:
- **[kernel/patches/0001-fugu-moorefield-linux-7.0.patch](../kernel/patches/0001-fugu-moorefield-linux-7.0.patch)** (against Ubuntu 26.04's official `linux-source-7.0.0`)
- **[kernel/fugu-7.0.config](../kernel/fugu-7.0.config)** (full verified `.config` with Ubuntu AppArmor 4 enabled)

Below is why each patch group is required on the Intel Atom Z3560 ("Moorefield" / `CPUID 0x506A0`) Nexus Player.

---

## 1. Full `500 MHz – 1.833 GHz` CPU Frequency Scaling (`drivers/cpufreq/intel_pstate.c`)

Mainline `intel_pstate.c` matches Bay Trail (`INTEL_ATOM_SILVERMONT`, `0x37`) and Cherry Trail (`INTEL_ATOM_AIRMONT`, `0x4C`), but omits Merrifield (`0x4A`) and Moorefield (`INTEL_ATOM_SILVERMONT_MID2`, `0x5A`), leaving the Nexus Player permanently stuck at its `1.00 GHz` boot clock (`intel_pstate: CPU model not supported`).

Reading the live Atom Z3560 MSRs confirmed the exact silicon-fused P-state points:
- `MSR_FSB_FREQ` (`0xCD`) = `0` → **`83.333 MHz`** bus clock (`freq_desc_ann` in `tsc_msr.c`)
- `MSR_ATOM_CORE_RATIOS` (`0x66A`) = `0x000c0402` → `LFM = 4` (`333 MHz`), `HFM = 12` (`1.00 GHz`)
- `MSR_ATOM_CORE_VIDS` (`0x66B`) = `0x00382e2e` → `LFM VID = 0x2e`, `HFM VID = 0x38`
- `MSR_ATOM_CORE_TURBO_RATIOS` (`0x66C`) = `0x16161616` → 1/2/3/4-core Burst = **`22` (`1.833 GHz`)**
- `MSR_ATOM_CORE_TURBO_VIDS` (`0x66D`) = `0x4d4d4d4d` → Burst VID = **`0x4d`**

Piecewise linear ceiling interpolation (`DIV_ROUND_UP`) across `(4, 0x2e) → (12, 0x38) → (22, 0x4d)` reproduces **all 17 entries of the factory SFI `FREQ` table** (`500 MHz = 0x0631` through `1833 MHz = 0x164d`) bit-for-bit. `moorefield_funcs` implements this using `rdmsrq_safe()` with safe fallbacks, exposing `500 MHz – 1.833 GHz` via `intel_cpufreq` + `schedutil`.

---

## 2. Micro-USB Composite Gadget (`drivers/usb/dwc3/{dwc3-pci.c,core.c,gadget.c}`)

Getting the Nexus Player's Micro-USB port (`00:11.0`, Synopsys DWC3 `8086:119e`) to enumerate as a composite **`CDC ACM` serial + `CDC NCM` Ethernet** USB gadget required solving three hardware/driver bugs:

1. **Shady Cove PMIC `DP/DM` Analog Switch & `VUSBPHY` (`dwc3-pci.c`):**
   - `fugu` uses the SoC's internal **UTMI** USB2 PHY (`SCCB_USB_CFG` `0xff03a018 = 0x00003b80`), **not** an external ULPI PHY.
   - `droidboot` leaves Shady Cove PMIC's `DP/DM` analog isolation switch open (`PMIC_USBPHYCTRL` `0x30 = 0x00`) on handoff. Writing `VUSBPHY` (`0xAF` bit 2), `PMIC_USBPHYCTRL` (`0x30` bit 0 = `1`), and `PMIC_USBIDCTRL` (`0x19 = 0x03`) via `intel_scu_ipc` connects the physical USB data lines.
2. **Restoring `DWC3_OCTL_PERIMODE` after Soft Reset (`gadget.c`, `core.c`):**
   - Mainline `dwc3_gadget_soft_connect()` calls `dwc3_core_soft_reset()`, which resets `DWC3_OCTL` from `0x40` (`PERIMODE`) back to `0x00` (host mode) immediately before asserting `DCTL.RUN_STOP`. Restoring `DWC3_OCTL = DWC3_OCTL_PERIMODE` after soft reset and calling `pm_runtime_forbid()` keeps the controller in peripheral mode.
3. **Disabling Unimplemented Device Hibernation (`core.c`):**
   - Mainline `dwc3_core_setup_global_control()` enabled `DWC3_GCTL_GBLHIBERNATIONEN` (`BIT(1)`) in peripheral mode without scratchpad buffers, locking `DSTS.DEVCTRLHLT = 1` (`-ETIMEDOUT`). Clearing `GBLHIBERNATIONEN` in peripheral mode resolves the timeout cleanly.

---

## 3. Moorefield CPA Page-Attribute Freeze & Loadable `.ko` Module Safety

On Intel Moorefield (`0x5A`), splitting 2 MiB direct-map pages via x86 CPA (`change_page_attr_set_clr` / `set_memory_*`) triggers a hard CPU freeze:
- **Boot kernel protection:** Booting with `nopti rodata=off` avoids kernel direct-map CPA during `mark_readonly()` / `free_kernel_image_pages()`.
- **CPA-safe loadable `.ko` modules (`arch/x86/Kconfig`, `arch/x86/mm/init.c`, `mm/execmem.c`, `kernel/module/strict_rwx.c`):** Linux 6.12+ uses `EXECMEM_ROX` (2 MiB direct-map CPA) and `VM_FLUSH_RESET_PERMS` (direct-map CPA on `MOD_INIT_TEXT` free at the end of every `modprobe`). Exposing `ARCH_OPTIONAL_KERNEL_RWX` on x86, disabling `CONFIG_STRICT_KERNEL_RWX` and `CONFIG_STRICT_MODULE_RWX`, allocating module text with `PAGE_KERNEL_EXEC`, and omitting `VM_FLUSH_RESET_PERMS` allows `modprobe` / `rmmod` (`kvm_intel`, `wireguard`, `nf_tables`, `bnep`, `exfat`, `fuse`, `overlay`, etc.) to run with **zero** CPA calls.
- **Silvermont `x86-64-v2` ISA Safety Under Ubuntu 26.04 GCC 15 (`arch/x86/Makefile`, `arch/x86/boot/compressed/Makefile`):** Ubuntu 26.04's `gcc 15.2` defaults to `-march=x86-64-v3`, which emits `BMI1`/`BMI2` (`rorx`, `andn`) in `arch/x86/boot/compressed/` where `KBUILD_CFLAGS` is reset — causing an early-boot `#UD` triple-fault on the Silvermont Atom Z3560. Explicitly appending `-march=x86-64 -mtune=silvermont` in both Makefiles keeps the entire kernel and decompressor 100% Silvermont-clean.
- **Bare-metal `x86_64-elf-gcc` SMP Stack Canary (`arch/x86/Makefile`):** Explicitly passing `-mstack-protector-guard=tls` ensures bare-metal `x86_64-elf-gcc` emits `%gs:__ref_stack_chk_guard(%rip)` matching `EXPORT_SYMBOL(__ref_stack_chk_guard)` instead of defaulting to unexported global `__stack_chk_guard`.

> [!WARNING]
> **Cross-Compiling Without `objtool`:** If you cross-compile on macOS with `CONFIG_OBJTOOL=n`, keep `CONFIG_MITIGATION_RETPOLINE=n` and `CONFIG_MITIGATION_RETHUNK=n`. Enabling `MITIGATION_RETHUNK` without `objtool` leaves `.return_sites` empty while `arch/x86/lib/retpoline.S` patches `__x86_return_thunk` to `jmp warn_thunk_thunk`, causing an immediate early-boot recursion hang. (On native Linux `x86_64` hosts where `CONFIG_OBJTOOL=y` is available, retpoline works normally.)

---

## 4. Intel MID Platform, Watchdog & Boot Warning Cleanups

- **Disarming the 90-Second Boot Watchdog (`drivers/watchdog/intel-mid_wdt.c`):** Sends `SCU_WATCHDOG_STOP` on probe so Linux stays up indefinitely unless userspace explicitly opens `/dev/watchdog`.
- **Moorefield PCI IDs & Power Domains (`arch/x86/platform/intel-mid/*`, `drivers/pci/pci-mid.c`, `drivers/dma/dw/pci.c`, `drivers/mmc/host/sdhci-pci-core.c`):** Registers Moorefield (`0x5A`) MID platform quirks, `GDMA` (`8086:1497`), and `SDHCI` (`8086:1490`/`1491`/`1492`).
- **Clean `dmesg` Audit:**
  - `drivers/gpio/gpio-merrifield.c`: Uses dynamic GPIO base (`-1`) under ACPI to eliminate the deprecated static-base warning.
  - `drivers/tty/serial/8250/8250_mid.c`: Skips Tangier/Moorefield shared HSU global register function `00:04.0` before `pcim_enable_device()`, eliminating `-16` (`-EBUSY`) probe error spam.
  - `drivers/usb/host/ehci-pci.c`: Adds `8086:119e` (`DWC3`) to `bypass_pci_id_table[]`, eliminating `-110` (`-ETIMEDOUT`) EHCI probe errors.
  - `drivers/mmc/host/sdhci-pci-core.c`: Checks `gpiod_count()` under ACPI before requesting card-detect GPIOs on the unpopulated MicroSD slot (`00:01.2`).
