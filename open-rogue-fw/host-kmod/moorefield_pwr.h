/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * Intel Moorefield (Anniedale / Atom Z3560) PowerVR G6430 P-Unit & Wrapper
 * power-sequencing definitions.
 */
#ifndef OPEN_ROGUE_MOOREFIELD_PWR_H
#define OPEN_ROGUE_MOOREFIELD_PWR_H

#include <linux/io.h>
#include <linux/pci.h>
#include <linux/types.h>

#define PCI_VENDOR_ID_INTEL_MRFLD   0x8086
#define PCI_DEVICE_ID_MOOREFIELD_GX 0x1480

/* BAR0 sub-region offsets on 0000:00:02.0 (32 MiB MMADR) */
#define MRFLD_VDC_OFFSET            0x000000U
#define MRFLD_VDC_SIZE              0x004000U
#define MRFLD_RGX_OFFSET            0x100000U
#define MRFLD_RGX_SIZE              0x010000U
#define MRFLD_GFX_WRAPPER_OFFSET    0x160000U
#define MRFLD_GFX_WRAPPER_SIZE      0x001000U

/* VDC top-level interrupt routing for RGX */
#define PSB_INT_IDENTITY_R          0x20A4U
#define PSB_INT_MASK_R              0x20A8U
#define PSB_INT_ENABLE_R            0x20A0U
#define PSB_IRQ_RGX_FLAG            BIT(18)

/* P-Unit IOSF-MBI port 0x04 North Complex registers */
#define MRFLD_PUNIT_PORT            0x04U
#define MRFLD_GFX_SS_PM0            0x30U
#define MRFLD_GFX_SS_PM1            0x31U
#define MRFLD_NC_PM_SSS             0x3FU

/* GFX_SS_PM0 2-bit island masks (bits [7:0] = target, bits [31:24] = status) */
#define MRFLD_GFX_SLC_MASK          0x03U /* [1:0] */
#define MRFLD_GFX_SDKCK_MASK        0x0CU /* [3:2] Sidekick (META, BIF, TLA) */
#define MRFLD_GFX_RSCD_MASK         0x30U /* [5:4] Rascal + 4 Dusts (USCs) */
#define MRFLD_GFX_SLC_LDO_MASK      0xC0U /* [7:6] SLC LDO rail */
#define MRFLD_GFX_SSS_SHIFT         24U

/* GFX_SS_PM1 frequency fields (bits [4:0]=target, bit 7=VALID, bits [28:24]=status) */
#define MRFLD_IP_FREQ_VALID         0x80U
#define MRFLD_IP_FREQ_MASK          0x1FU
#define MRFLD_IP_FREQ_STAT_SHIFT    24U

#define MRFLD_FREQ_200_MHZ          0x0FU
#define MRFLD_FREQ_213_MHZ          0x0EU
#define MRFLD_FREQ_266_MHZ          0x0BU
#define MRFLD_FREQ_320_MHZ          0x09U
#define MRFLD_FREQ_355_MHZ          0x08U
#define MRFLD_FREQ_400_MHZ          0x07U
#define MRFLD_FREQ_457_MHZ          0x06U
#define MRFLD_FREQ_533_MHZ          0x05U

int moorefield_gfx_power_up(void __iomem *wrapper_regs);
int moorefield_gfx_power_down(void);
void moorefield_gfx_dump_punit(const char *tag);
int moorefield_gfx_get_freq_mhz(void);
int moorefield_gfx_set_freq_mhz(u32 mhz, u32 *realized_mhz);

#endif /* OPEN_ROGUE_MOOREFIELD_PWR_H */
