// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * Intel Moorefield (Atom Z3560 / Anniedale) PowerVR G6430 P-Unit & Wrapper
 * power-up / power-down implementation for mainline Linux 6.18+.
 *
 * Note: Mainline iosf_mbi.c omits Moorefield's C-Unit PCI ID (8086:1470), so
 * if iosf_mbi_available() is false, we talk directly to 0000:00:00.0's message
 * bus registers (MCR=0xD0, MDR=0xD4, MCRX=0xD8), matching intel_mid_pcihelpers.
 */

#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/spinlock.h>
#include <asm/iosf_mbi.h>

#include "moorefield_pwr.h"

static DEFINE_MUTEX(mrfld_punit_mutex);
static DEFINE_SPINLOCK(mrfld_msgbus_lock);

static int mrfld_msgbus_rw(u8 port, u32 reg, u32 *val, bool is_write)
{
	struct pci_dev *root;
	unsigned long flags;
	u8 op = is_write ? MBI_REG_WRITE : MBI_REG_READ;
	u32 mcr = ((u32)op << 24) | ((u32)port << 16) | ((reg & 0xFFU) << 8) | MBI_ENABLE;
	u32 mcrx = reg & 0xFFFFFF00U;

	if (iosf_mbi_available()) {
		if (is_write)
			return iosf_mbi_write(port, MBI_REG_WRITE, reg, *val);
		return iosf_mbi_read(port, MBI_REG_READ, reg, val);
	}

	root = pci_get_domain_bus_and_slot(0, 0, PCI_DEVFN(0, 0));
	if (!root)
		return -ENODEV;

	spin_lock_irqsave(&mrfld_msgbus_lock, flags);
	pci_write_config_dword(root, MBI_MCRX_OFFSET, mcrx);
	if (is_write) {
		pci_write_config_dword(root, MBI_MDR_OFFSET, *val);
		pci_write_config_dword(root, MBI_MCR_OFFSET, mcr);
	} else {
		pci_write_config_dword(root, MBI_MCR_OFFSET, mcr);
		pci_read_config_dword(root, MBI_MDR_OFFSET, val);
	}
	spin_unlock_irqrestore(&mrfld_msgbus_lock, flags);

	pci_dev_put(root);
	return 0;
}

static int mrfld_punit_read32(u32 reg, u32 *val)
{
	return mrfld_msgbus_rw(MRFLD_PUNIT_PORT, reg, val, false);
}

static int mrfld_punit_write32(u32 reg, u32 val)
{
	return mrfld_msgbus_rw(MRFLD_PUNIT_PORT, reg, &val, true);
}

static void mrfld_punit_lock(void)
{
	if (iosf_mbi_available())
		iosf_mbi_punit_acquire();
	else
		mutex_lock(&mrfld_punit_mutex);
}

static void mrfld_punit_unlock(void)
{
	if (iosf_mbi_available())
		iosf_mbi_punit_release();
	else
		mutex_unlock(&mrfld_punit_mutex);
}

void moorefield_gfx_dump_punit(const char *tag)
{
	u32 pm0 = 0, pm1 = 0, sss = 0;

	mrfld_punit_lock();
	mrfld_punit_read32(MRFLD_GFX_SS_PM0, &pm0);
	mrfld_punit_read32(MRFLD_GFX_SS_PM1, &pm1);
	mrfld_punit_read32(MRFLD_NC_PM_SSS, &sss);
	mrfld_punit_unlock();

	pr_info("open_rogue [%s]: GFX_SS_PM0=0x%08x GFX_SS_PM1=0x%08x NC_PM_SSS=0x%08x\n",
		tag, pm0, pm1, sss);
}

static int mrfld_set_island_mask(u32 island_mask, bool power_up)
{
	u32 pm0 = 0, target, status;
	int i, ret;

	ret = mrfld_punit_read32(MRFLD_GFX_SS_PM0, &pm0);
	if (ret)
		return ret;

	if (power_up)
		target = pm0 & ~island_mask; /* 0b00 = D0i0 (powered on) */
	else
		target = pm0 | island_mask;  /* 0b11 = D0i3 (power gated) */

	if ((pm0 & 0xFFU) == (target & 0xFFU)) {
		status = (pm0 >> MRFLD_GFX_SSS_SHIFT) & island_mask;
		if ((power_up && status == 0) || (!power_up && status == island_mask))
			return 0;
	}

	ret = mrfld_punit_write32(MRFLD_GFX_SS_PM0, target);
	if (ret)
		return ret;

	for (i = 0; i < 50000; i++) {
		ret = mrfld_punit_read32(MRFLD_GFX_SS_PM0, &pm0);
		if (ret)
			return ret;
		status = (pm0 >> MRFLD_GFX_SSS_SHIFT) & island_mask;
		if (power_up && status == 0)
			return 0;
		if (!power_up && status == island_mask)
			return 0;
		udelay(10);
	}

	pr_err("open_rogue: P-Unit timeout mask=0x%02x up=%d GFX_SS_PM0=0x%08x\n",
	       island_mask, power_up, pm0);
	return -ETIMEDOUT;
}

static void mrfld_apply_wrapper_workarounds(void __iomem *wrapper_regs)
{
	u32 val;

	/* HSD 4568161 / 4582997: disable local idle & trunk clock gating on SLC */
	val = readl(wrapper_regs + 0x00);
	val |= BIT(0) | BIT(1) | BIT(8);
	writel(val, wrapper_regs + 0x00);

	/* PnP wrapper init (0x160008 = 0) */
	writel(0x0, wrapper_regs + 0x08);

	/* ANN HSD 4613012 / 5129793: GCLIP_CONTROL PFI credits = 25 (0x19) */
	val = readl(wrapper_regs + 0x20);
	val &= ~(BIT(18) | BIT(17));
	val |= BIT(23) | BIT(20) | BIT(19) | BIT(16) | BIT(8);
	writel(val, wrapper_regs + 0x20);

	/* GCILP_ARB_CONTROL weights = 0x333333 */
	val = readl(wrapper_regs + 0x28);
	val |= 0x00333333U;
	writel(val, wrapper_regs + 0x28);
	(void)readl(wrapper_regs + 0x28);
}

int moorefield_gfx_power_up(void __iomem *wrapper_regs)
{
	int ret;

	mrfld_punit_lock();

	/* Hardware SAS power-up order: SLC_LDO -> SLC -> SDKCK -> RSCD */
	ret = mrfld_set_island_mask(MRFLD_GFX_SLC_LDO_MASK, true);
	if (ret)
		goto out;

	ret = mrfld_set_island_mask(MRFLD_GFX_SLC_MASK, true);
	if (ret)
		goto out;

	if (wrapper_regs)
		mrfld_apply_wrapper_workarounds(wrapper_regs);

	ret = mrfld_set_island_mask(MRFLD_GFX_SDKCK_MASK, true);
	if (ret)
		goto out;

	/* Ensure GPU PLL frequency is active in GFX_SS_PM1 (0x09 = 320 MHz, 0x80 = VALID) */
	{
		u32 pm1 = 0;
		int j;

		mrfld_punit_read32(MRFLD_GFX_SS_PM1, &pm1);
		if (((pm1 >> 24) & 0x1FU) == 0U) {
			mrfld_punit_write32(MRFLD_GFX_SS_PM1, 0x80U | 0x09U);
			for (j = 0; j < 2000; j++) {
				mrfld_punit_read32(MRFLD_GFX_SS_PM1, &pm1);
				if ((pm1 & 0x80U) == 0U)
					break;
				udelay(1);
			}
		}
	}

	ret = mrfld_set_island_mask(MRFLD_GFX_RSCD_MASK, true);

out:
	mrfld_punit_unlock();
	return ret;
}

int moorefield_gfx_power_down(void)
{
	int ret;

	mrfld_punit_lock();
	ret = mrfld_set_island_mask(MRFLD_GFX_RSCD_MASK, false);
	if (!ret)
		ret = mrfld_set_island_mask(MRFLD_GFX_SDKCK_MASK, false);
	mrfld_punit_unlock();

	return ret;
}

struct mrfld_freq_entry {
	u32 mhz;
	u8 code;
};

static const struct mrfld_freq_entry mrfld_gpu_freqs[] = {
	{ 200, MRFLD_FREQ_200_MHZ },
	{ 213, MRFLD_FREQ_213_MHZ },
	{ 266, MRFLD_FREQ_266_MHZ },
	{ 320, MRFLD_FREQ_320_MHZ },
	{ 355, MRFLD_FREQ_355_MHZ },
	{ 400, MRFLD_FREQ_400_MHZ },
	{ 457, MRFLD_FREQ_457_MHZ },
	{ 533, MRFLD_FREQ_533_MHZ },
};

static u32 mrfld_freq_code_to_mhz(u32 code)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(mrfld_gpu_freqs); i++) {
		if (mrfld_gpu_freqs[i].code == code)
			return mrfld_gpu_freqs[i].mhz;
	}
	/* Fallback for Tangier/Moorefield PLL divider formula: 1600 / ((code + 1) / 2) */
	if (code > 0 && code <= 0x1FU)
		return 3200U / (code + 1U);
	return 0;
}

static u8 mrfld_mhz_to_freq_code(u32 mhz)
{
	unsigned int i;
	u8 best = MRFLD_FREQ_200_MHZ;

	for (i = 0; i < ARRAY_SIZE(mrfld_gpu_freqs); i++) {
		if (mrfld_gpu_freqs[i].mhz <= mhz)
			best = mrfld_gpu_freqs[i].code;
	}
	return best;
}

static int mrfld_pm1_wait_locked(u32 *stat_code)
{
	u32 pm1 = 0;
	int i, ret;

	for (i = 0; i < 50000; i++) {
		ret = mrfld_punit_read32(MRFLD_GFX_SS_PM1, &pm1);
		if (ret)
			return ret;
		if ((pm1 & MRFLD_IP_FREQ_VALID) == 0U) {
			if (stat_code)
				*stat_code = (pm1 >> MRFLD_IP_FREQ_STAT_SHIFT) &
					     MRFLD_IP_FREQ_MASK;
			return 0;
		}
		udelay(10);
	}
	return -EBUSY;
}

int moorefield_gfx_get_freq_mhz(void)
{
	u32 pm1 = 0;
	int ret;

	mrfld_punit_lock();
	ret = mrfld_punit_read32(MRFLD_GFX_SS_PM1, &pm1);
	mrfld_punit_unlock();
	if (ret)
		return ret;

	return (int)mrfld_freq_code_to_mhz((pm1 >> MRFLD_IP_FREQ_STAT_SHIFT) &
					   MRFLD_IP_FREQ_MASK);
}

int moorefield_gfx_set_freq_mhz(u32 mhz, u32 *realized_mhz)
{
	u8 code = mrfld_mhz_to_freq_code(mhz);
	u32 rlzd_code = 0;
	int ret;

	mrfld_punit_lock();
	ret = mrfld_pm1_wait_locked(NULL);
	if (ret)
		goto out;

	ret = mrfld_punit_write32(MRFLD_GFX_SS_PM1, MRFLD_IP_FREQ_VALID | code);
	if (ret)
		goto out;

	ret = mrfld_pm1_wait_locked(&rlzd_code);
	if (!ret && realized_mhz)
		*realized_mhz = mrfld_freq_code_to_mhz(rlzd_code);

out:
	mrfld_punit_unlock();
	return ret;
}
