#!/opt/homebrew/bin/bash
set -euo pipefail

export PATH="/opt/homebrew/opt/gnu-sed/libexec/gnubin:/opt/homebrew/opt/gawk/libexec/gnubin:/opt/homebrew/opt/make/libexec/gnubin:/opt/homebrew/opt/bison/bin:/opt/homebrew/opt/flex/bin:/opt/homebrew/opt/bc/bin:/opt/homebrew/opt/openssl@3/bin:/opt/homebrew/bin:$PATH"

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_ROOT="$ROOT_DIR/build"
HOST_INC="$BUILD_ROOT/host-include"
KDIR="$BUILD_ROOT/linux-6.18.67"

mkdir -p "$HOST_INC"
if [ ! -f "$HOST_INC/elf.h" ] || [ "$(wc -l < "$HOST_INC/elf.h")" -lt 2000 ]; then
  curl -sL --max-time 10 -o "$HOST_INC/elf.h" "https://sourceware.org/git/?p=glibc.git;a=blob_plain;f=elf/elf.h;hb=HEAD"
  sed -i 's/#include <features.h>/#include <stdint.h>/' "$HOST_INC/elf.h"
  sed -i 's/__BEGIN_DECLS//g; s/__END_DECLS//g' "$HOST_INC/elf.h"
fi

cat > "$HOST_INC/byteswap.h" << 'EOF'
#pragma once
#include <libkern/OSByteOrder.h>
#define bswap_16(x) OSSwapInt16(x)
#define bswap_32(x) OSSwapInt32(x)
#define bswap_64(x) OSSwapInt64(x)
EOF

cat > "$HOST_INC/endian.h" << 'EOF'
#pragma once
#include <libkern/OSByteOrder.h>
#define __LITTLE_ENDIAN 1234
#define __BIG_ENDIAN    4321
#define __BYTE_ORDER    __LITTLE_ENDIAN
#define le16toh(x) OSSwapLittleToHostInt16(x)
#define le32toh(x) OSSwapLittleToHostInt32(x)
#define le64toh(x) OSSwapLittleToHostInt64(x)
#define htole16(x) OSSwapHostToLittleInt16(x)
#define htole32(x) OSSwapHostToLittleInt32(x)
#define htole64(x) OSSwapHostToLittleInt64(x)
#define be16toh(x) OSSwapBigToHostInt16(x)
#define be32toh(x) OSSwapBigToHostInt32(x)
#define be64toh(x) OSSwapBigToHostInt64(x)
#define htobe16(x) OSSwapHostToBigInt16(x)
#define htobe32(x) OSSwapHostToBigInt32(x)
#define htobe64(x) OSSwapHostToBigInt64(x)
EOF

cat > "$HOST_INC/malloc.h" << 'EOF'
#pragma once
#include <stdlib.h>
EOF

cd "$KDIR"

export C_INCLUDE_PATH="$HOST_INC:/opt/homebrew/opt/openssl@3/include"
export LIBRARY_PATH="/opt/homebrew/opt/openssl@3/lib"

make ARCH=x86_64 CROSS_COMPILE=x86_64-elf- KBUILD_HOSTLDFLAGS="-L/opt/homebrew/opt/openssl@3/lib" SHELL=/opt/homebrew/bin/bash x86_64_defconfig

# Disable macOS-unfriendly ELF surgery tools & bulky desktop GPU drivers
./scripts/config \
  --disable WERROR \
  --disable X86_KERNEL_IBT \
  --disable MITIGATION_RETPOLINE \
  --disable MITIGATION_RETHUNK \
  --disable MITIGATION_SLS \
  --disable MITIGATION_CALL_DEPTH_TRACKING \
  --disable MITIGATION_IBRS_ENTRY \
  --disable MITIGATION_SRSO \
  --disable OBJTOOL \
  --disable STACK_VALIDATION \
  --disable NOINSTR_VALIDATION \
  --disable DEBUG_ENTRY \
  --disable FTRACE \
  --disable KPROBES \
  --disable KCOV \
  --disable UNWINDER_ORC \
  --enable  UNWINDER_FRAME_POINTER \
  --disable DEBUG_INFO \
  --disable DEBUG_INFO_BTF \
  --disable IKHEADERS \
  --disable MODULE_SIG \
  --disable SECURITY_SELINUX \
  --disable SYSTEM_TRUSTED_KEYRING \
  --disable DRM_AMDGPU \
  --disable DRM_RADEON \
  --disable DRM_NOUVEAU \
  --disable DRM_I915 \
  --disable DRM_XE \
  --disable SOUND \
  --disable INFINIBAND \
  --disable ISDN \
  --disable VIRTUALIZATION \
  --disable KVM \
  --disable XEN \
  --disable HIBERNATION

# Enable Nexus Player (fugu - Intel Atom Z3560 Moorefield/Anniedale) + Ubuntu systemd support
./scripts/config \
  --set-val NR_CPUS 4 \
  --enable  SMP \
  --enable  ACPI \
  --enable  PCI \
  --enable  PCI_MMCONFIG \
  --enable  X86_INTEL_MID \
  --enable  INTEL_SCU_IPC \
  --enable  INTEL_SCU_PCI \
  --enable  INTEL_MID_WATCHDOG \
  --enable  PINCTRL \
  --enable  PINCTRL_INTEL \
  --enable  PINCTRL_TANGIER \
  --enable  PINCTRL_MOOREFIELD \
  --enable  GPIOLIB \
  --enable  GPIO_CDEV \
  --enable  GPIO_TANGIER \
  --enable  GPIO_MERRIFIELD \
  --enable  DMADEVICES \
  --enable  DW_DMAC_CORE \
  --enable  DW_DMAC_PCI \
  --enable  HSU_DMA \
  --enable  HSU_DMA_PCI \
  --enable  SERIAL_8250 \
  --enable  SERIAL_8250_CONSOLE \
  --enable  SERIAL_8250_PCI \
  --enable  SERIAL_8250_MID \
  --enable  SERIAL_DEV_BUS \
  --enable  SERIAL_DEV_CTRL_TTYPORT \
  --enable  I2C \
  --enable  I2C_CHARDEV \
  --enable  I2C_DESIGNWARE_CORE \
  --enable  I2C_DESIGNWARE_PCI \
  --enable  SPI \
  --enable  SPI_PXA2XX \
  --enable  SPI_PXA2XX_PCI \
  --enable  PWM \
  --enable  PWM_LPSS \
  --enable  PWM_LPSS_PCI \
  --enable  MMC \
  --enable  MMC_BLOCK \
  --enable  MMC_SDHCI \
  --enable  MMC_SDHCI_PCI \
  --enable  USB_SUPPORT \
  --enable  USB \
  --enable  USB_XHCI_HCD \
  --enable  USB_XHCI_PCI \
  --enable  USB_EHCI_HCD \
  --enable  USB_EHCI_PCI \
  --enable  USB_STORAGE \
  --enable  USB_NET_DRIVERS \
  --enable  USB_RTL8152 \
  --enable  USB_USBNET \
  --enable  USB_NET_AX88179_178A \
  --enable  USB_NET_AX8817X \
  --enable  USB_NET_CDCETHER \
  --enable  USB_NET_CDCNCM \
  --enable  USB_ROLE_SWITCH \
  --disable USB_ULPI_BUS \
  --disable USB_DWC3_ULPI \
  --enable  GENERIC_PHY \
  --disable PHY_TUSB1210 \
  --enable  USB_DWC3 \
  --enable  USB_DWC3_PCI \
  --enable  USB_DWC3_DUAL_ROLE \
  --enable  USB_GADGET \
  --enable  USB_CONFIGFS \
  --enable  USB_CONFIGFS_SERIAL \
  --enable  USB_CONFIGFS_ACM \
  --enable  USB_CONFIGFS_NCM \
  --enable  USB_CONFIGFS_ECM \
  --enable  USB_CONFIGFS_RNDIS \
  --enable  NOP_USB_XCEIV \
  --enable  SYSFB \
  --enable  SYSFB_SIMPLEFB \
  --enable  DRM \
  --enable  DRM_SIMPLEDRM \
  --enable  DRM_FBDEV_EMULATION \
  --enable  FB \
  --enable  FB_EFI \
  --enable  FB_VESA \
  --enable  FB_SIMPLE \
  --enable  FRAMEBUFFER_CONSOLE \
  --enable  VT \
  --enable  VT_CONSOLE \
  --enable  PSTORE \
  --enable  PSTORE_CONSOLE \
  --enable  PSTORE_PMSG \
  --enable  PSTORE_RAM \
  --enable  REED_SOLOMON \
  --enable  CFG80211 \
  --enable  BRCMUTIL \
  --enable  BRCMFMAC \
  --enable  BRCMFMAC_SDIO \
  --enable  BT \
  --enable  BT_BREDR \
  --enable  BT_LE \
  --enable  BT_RFCOMM \
  --enable  BT_HIDP \
  --enable  BT_HCIUART \
  --enable  BT_HCIUART_SERDEV \
  --enable  BT_HCIUART_H4 \
  --enable  BT_HCIUART_BCM \
  --enable  BT_BCM \
  --enable  INPUT_KEYBOARD \
  --enable  KEYBOARD_GPIO \
  --enable  INPUT_EVDEV \
  --enable  INPUT_UINPUT \
  --enable  UHID \
  --enable  HID_GENERIC \
  --enable  BT_HIDP \
  --enable  RTC_CLASS \
  --enable  RTC_DRV_CMOS \
  --enable  DEVTMPFS \
  --enable  DEVTMPFS_MOUNT \
  --enable  EXT4_FS \
  --enable  EXT4_FS_POSIX_ACL \
  --enable  EXT4_FS_SECURITY \
  --enable  VFAT_FS \
  --enable  OVERLAY_FS \
  --enable  FUSE_FS \
  --enable  AUTOFS_FS \
  --enable  TMPFS \
  --enable  TMPFS_POSIX_ACL \
  --enable  CONFIGFS_FS \
  --enable  CGROUPS \
  --enable  MEMCG \
  --enable  CGROUP_SCHED \
  --enable  CGROUP_PIDS \
  --enable  CGROUP_FREEZER \
  --enable  CGROUP_DEVICE \
  --enable  CPUSETS \
  --enable  CGROUP_CPUACCT \
  --enable  CGROUP_BPF \
  --enable  BPF_SYSCALL \
  --enable  NAMESPACES \
  --enable  USER_NS \
  --enable  SECCOMP \
  --enable  INOTIFY_USER \
  --enable  FANOTIFY \
  --enable  POSIX_MQUEUE \
  --enable  SYSVIPC \
  --enable  ZRAM \
  --enable  ZRAM_BACKEND_LZO \
  --enable  ZRAM_BACKEND_ZSTD \
  --enable  ZSMALLOC \
  --enable  SWAP

make ARCH=x86_64 CROSS_COMPILE=x86_64-elf- KBUILD_HOSTLDFLAGS="-L/opt/homebrew/opt/openssl@3/lib" SHELL=/opt/homebrew/bin/bash olddefconfig

echo "=== Verifying critical fugu options in .config ==="
grep -E "CONFIG_(OBJTOOL|X86_INTEL_MID|PINCTRL_MOOREFIELD|GPIO_MERRIFIELD|MMC_SDHCI_PCI|USB_DWC3_PCI|USB_CONFIGFS_ACM|DRM_SIMPLEDRM|PSTORE_RAM|BRCMFMAC_SDIO|BT_HCIUART_BCM)" .config

make -j$(sysctl -n hw.ncpu) ARCH=x86_64 CROSS_COMPILE=x86_64-elf- KAFLAGS="-Wa,--divide" KCFLAGS="-Wa,--divide" KBUILD_HOSTLDFLAGS="-L/opt/homebrew/opt/openssl@3/lib" SHELL=/opt/homebrew/bin/bash bzImage

ls -lh arch/x86/boot/bzImage
