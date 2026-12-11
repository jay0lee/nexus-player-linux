// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * Phase 1 Silicon Probe: Power up Moorefield G6430 (0000:00:02.0),
 * read RGX_CR_CORE_ID / RGX_CR_CORE_REVISION, reset RGX (preserving shared SLC),
 * and read META_CR_CORE_ID & T0 registers over the live META Slave Port.
 */

#include <linux/delay.h>
#include <linux/io.h>
#include <linux/io-64-nonatomic-lo-hi.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/pci.h>

#include "moorefield_pwr.h"
#include "../firmware/include/rogue_cr.h"

static inline u32 rgx_read32(void __iomem *rgx, u32 off)
{
	return readl(rgx + off);
}

static inline void rgx_write32(void __iomem *rgx, u32 off, u32 val)
{
	writel(val, rgx + off);
}

static inline u64 rgx_read64(void __iomem *rgx, u32 off)
{
	return lo_hi_readq(rgx + off);
}

static inline void rgx_write64(void __iomem *rgx, u32 off, u64 val)
{
	lo_hi_writeq(val, rgx + off);
}

static int meta_sp_wait_ready(void __iomem *rgx)
{
	u32 mask = RGX_CR_META_SP_MSLVCTRL1_READY_EN | RGX_CR_META_SP_MSLVCTRL1_GBLIDLE_EN;
	int i;

	for (i = 0; i < 10000; i++) {
		u32 v = rgx_read32(rgx, RGX_CR_META_SP_MSLVCTRL1);
		if ((v & mask) == mask)
			return 0;
		udelay(1);
	}
	return -ETIMEDOUT;
}

static int meta_sp_read32(void __iomem *rgx, u32 meta_addr, u32 *out)
{
	int ret = meta_sp_wait_ready(rgx);
	if (ret)
		return ret;

	rgx_write32(rgx, RGX_CR_META_SP_MSLVCTRL0, meta_addr | RGX_CR_META_SP_MSLVCTRL0_RD_EN);
	(void)rgx_read32(rgx, RGX_CR_META_SP_MSLVCTRL0);

	ret = meta_sp_wait_ready(rgx);
	if (ret)
		return ret;

	*out = rgx_read32(rgx, RGX_CR_META_SP_MSLVDATAX);
	return 0;
}

static int meta_sp_write32(void __iomem *rgx, u32 meta_addr, u32 val)
{
	int ret = meta_sp_wait_ready(rgx);
	if (ret)
		return ret;

	rgx_write32(rgx, RGX_CR_META_SP_MSLVCTRL0, meta_addr);
	rgx_write32(rgx, RGX_CR_META_SP_MSLVDATAT, val);
	return meta_sp_wait_ready(rgx);
}

static int meta_core_reg_read(void __iomem *rgx, u32 core_reg, u32 *out)
{
	int ret, i;
	u32 rq = 0;

	ret = meta_sp_write32(rgx, META_CR_TXUXXRXRQ, core_reg | META_CR_TXUXXRXRQ_RDnWR_BIT);
	if (ret)
		return ret;

	for (i = 0; i < 1000; i++) {
		ret = meta_sp_read32(rgx, META_CR_TXUXXRXRQ, &rq);
		if (ret)
			return ret;
		if (rq & META_CR_TXUXXRXRQ_DREADY_BIT)
			return meta_sp_read32(rgx, META_CR_TXUXXRXDT, out);
		udelay(1);
	}
	return -ETIMEDOUT;
}

static int __init fugu_rgx_probe_init(void)
{
	struct pci_dev *pdev;
	resource_size_t bar0;
	void __iomem *wrapper = NULL;
	void __iomem *rgx = NULL;
	u64 core_id, core_rev, changeset, clk_sts;
	u32 meta_id = 0, t0_en = 0, t0_sts = 0, t0_pc = 0;
	int ret;

	pdev = pci_get_device(PCI_VENDOR_ID_INTEL_MRFLD, PCI_DEVICE_ID_MOOREFIELD_GX, NULL);
	if (!pdev) {
		pr_err("open_rogue: PCI 8086:1480 not found\n");
		return -ENODEV;
	}

	ret = pci_enable_device(pdev);
	if (ret) {
		pr_err("open_rogue: pci_enable_device failed: %d\n", ret);
		goto out_put;
	}
	pci_set_master(pdev);

	bar0 = pci_resource_start(pdev, 0);
	pr_info("open_rogue: Found Moorefield Graphics 0000:00:02.0 BAR0=0x%llx\n",
		(unsigned long long)bar0);

	moorefield_gfx_dump_punit("pre-powerup");

	wrapper = ioremap(bar0 + MRFLD_GFX_WRAPPER_OFFSET, MRFLD_GFX_WRAPPER_SIZE);
	rgx = ioremap(bar0 + MRFLD_RGX_OFFSET, MRFLD_RGX_SIZE);
	if (!wrapper || !rgx) {
		ret = -ENOMEM;
		goto out_unmap;
	}

	ret = moorefield_gfx_power_up(wrapper);
	if (ret) {
		pr_err("open_rogue: moorefield_gfx_power_up failed: %d\n", ret);
		goto out_unmap;
	}
	moorefield_gfx_dump_punit("post-powerup");

	/* Read PowerVR G6430 identification registers */
	core_id = rgx_read64(rgx, RGX_CR_CORE_ID);
	core_rev = rgx_read64(rgx, RGX_CR_CORE_REVISION);
	changeset = rgx_read64(rgx, RGX_CR_CHANGESET_NUMBER);
	clk_sts = rgx_read64(rgx, RGX_CR_CLK_STATUS);

	pr_info("open_rogue: RGX_CR_CORE_ID       = 0x%016llx\n", core_id);
	pr_info("open_rogue: RGX_CR_CORE_REVISION = 0x%016llx (B=%llu V=%llu N=%llu C=%llu)\n",
		core_rev,
		(core_rev >> 24) & 0xFFULL,
		(core_rev >> 16) & 0xFFULL,
		(core_rev >> 8) & 0xFFULL,
		core_rev & 0xFFULL);
	pr_info("open_rogue: RGX_CR_CHANGESET     = 0x%016llx CLK_STATUS=0x%016llx\n",
		changeset, clk_sts);

	/* Soft-reset RGX (excluding shared SLC), configure Slave Boot, release META */
	rgx_write64(rgx, RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_ALL_NO_SLC);
	(void)rgx_read64(rgx, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(rgx, RGX_CR_SOFT_RESET,
		    RGX_CR_SOFT_RESET_ALL_NO_SLC ^ RGX_CR_SOFT_RESET_RASCALDUSTS_EN);
	(void)rgx_read64(rgx, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(rgx, RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_GARTEN_EN);
	(void)rgx_read64(rgx, RGX_CR_SOFT_RESET);
	udelay(10);

	/* Slave boot mode so META stays halted at T0ENABLE=0 until we load firmware */
	rgx_write32(rgx, RGX_CR_META_BOOT, 0);
	rgx_write64(rgx, RGX_CR_MTS_GARTEN_WRAPPER_CONFIG,
		    RGX_CR_MTS_GARTEN_IDLE_CTRL_META |
		    (7ULL << RGX_CR_MTS_GARTEN_FENCE_DM_SHIFT));
	udelay(10);

	/* Release GARTEN/META from reset */
	rgx_write64(rgx, RGX_CR_SOFT_RESET, 0);
	(void)rgx_read64(rgx, RGX_CR_SOFT_RESET);
	udelay(20);

	/* Enable Slave Port privilege & read META2 MTP218 Core ID + Thread 0 state */
	ret = meta_sp_write32(rgx, META_CR_SYSC_JTAG_THREAD, META_CR_SYSC_JTAG_PRIV_EN);
	if (ret) {
		pr_err("open_rogue: META Slave Port write failed: %d\n", ret);
		goto out_pwrdown;
	}

	ret = meta_sp_read32(rgx, META_CR_CORE_ID, &meta_id);
	meta_sp_read32(rgx, META_CR_T0ENABLE, &t0_en);
	meta_sp_read32(rgx, META_CR_T0STATUS, &t0_sts);
	meta_core_reg_read(rgx, META_COREREG_T0_PC, &t0_pc);

	pr_info("open_rogue: META_CR_CORE_ID      = 0x%08x (ver=0x%02x, expected 0x19=MTP218)\n",
		meta_id, (meta_id >> 16) & 0xFFU);
	pr_info("open_rogue: META T0: ENABLE=0x%08x STATUS=0x%08x PC=0x%08x\n",
		t0_en, t0_sts, t0_pc);

	{
		u32 v_02 = 0, v_04 = 0;
		int s;

		meta_sp_read32(rgx, 0x02000018U, &v_02);
		meta_sp_read32(rgx, 0x04000018U, &v_04);
		pr_info("open_rogue: META [0x02000018]=0x%08x [0x04000018]=0x%08x\n", v_02, v_04);

		for (s = 0; s < 12; s++) {
			u32 sb = 0, sl = 0, so0 = 0, so1 = 0;
			meta_sp_read32(rgx, META_CR_MMCU_SEGMENT_BASE(s), &sb);
			meta_sp_read32(rgx, META_CR_MMCU_SEGMENT_LIMIT(s), &sl);
			meta_sp_read32(rgx, META_CR_MMCU_SEGMENT_OUTA0(s), &so0);
			meta_sp_read32(rgx, META_CR_MMCU_SEGMENT_OUTA1(s), &so1);
			if (sb || sl || so0 || so1)
				pr_info("open_rogue: SEG[%2d]: BASE=0x%08x LIMIT=0x%08x OUT=0x%08x_%08x\n",
					s, sb, sl, so1, so0);
		}
	}

out_pwrdown:
	moorefield_gfx_power_down();
out_unmap:
	if (rgx)
		iounmap(rgx);
	if (wrapper)
		iounmap(wrapper);
out_put:
	pci_dev_put(pdev);
	/* Return -EAGAIN on one-shot probe so module unloads cleanly after logging */
	return ret ? ret : -EAGAIN;
}

static void __exit fugu_rgx_probe_exit(void)
{
}

module_init(fugu_rgx_probe_init);
module_exit(fugu_rgx_probe_exit);
MODULE_LICENSE("Dual MIT/GPL");
MODULE_DESCRIPTION("Moorefield PowerVR G6430 Silicon & META Slave Port Probe");
