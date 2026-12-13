// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_rgx_drm.c - Mainline Linux 6.18+ Atomic KMS + PSB_GTT + PowerVR G6430
 * 2D TLA DRM/GEM Driver for ASUS/Google Nexus Player (fugu).
 *
 * Unifies:
 *   - Intel Moorefield Atomic KMS (Primary Plane, 64x64 Hardware Cursor Plane,
 *     PSB_GTT zero-copy page-flipping, VBlank IRQs, and KMS fbcon emulation)
 *   - PowerVR G6430 (BVNC 1.72.4.12) open-rogue-fw META2 firmware boot, 128 MiB
 *     40-bit Rogue BIF MMU heap, and hardware 2D TLA blitter submission.
 */

#include <linux/aperture.h>
#include <linux/bitmap.h>
#include <linux/cacheflush.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/io-64-nonatomic-lo-hi.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/set_memory.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_device.h>
#include <drm/drm_drv.h>
#include <drm/drm_fbdev_shmem.h>
#include <drm/drm_file.h>
#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_ioctl.h>

#include "fugu_rgx_drv.h"
#include "fugu_rgx_pvr.h"
#include "../firmware/include/rogue_cr.h"
#include "../firmware/include/rogue_tla_csb.h"
#include "../include/uapi/fugu_rgx_drm.h"
#include "../build/1_72_4_12/open_rogue_fw_ldr_blob.h"

#define FUGU_MAX_OPS_PER_SUBMIT     4096U

static bool enable_kms = true;
module_param(enable_kms, bool, 0444);
MODULE_PARM_DESC(enable_kms, "Enable native Moorefield Atomic KMS (replaces simpledrm)");

static ulong scanout_phys = 0x3f700000UL;
module_param(scanout_phys, ulong, 0444);

static uint scanout_width = 1920U;
module_param(scanout_width, uint, 0444);

static uint scanout_height = 1080U;
module_param(scanout_height, uint, 0444);

static uint scanout_stride = 7680U;
module_param(scanout_stride, uint, 0444);

static uint gpu_freq_mhz = 533U;
module_param(gpu_freq_mhz, uint, 0644);
MODULE_PARM_DESC(gpu_freq_mhz, "Initial PowerVR G6430 clock frequency in MHz (200..533)");

struct ldr_hdr {
	u32 dev_id;
	u32 sl_code;
	u32 sl_data;
	u16 pc_ctrl;
	u16 crc;
} __packed;

struct ldr_l1 {
	u16 cmd;
	u16 length;
	u32 next;
	u32 cmd_data[];
} __packed;

struct ldr_l2 {
	u16 tag;
	u16 length;
	u8 data[];
} __packed;

static inline u32 rgx_read32(struct fugu_rgx_device *fdev, u32 off)
{
	return readl(fdev->rgx + off);
}

static inline void rgx_write32(struct fugu_rgx_device *fdev, u32 off, u32 val)
{
	writel(val, fdev->rgx + off);
}

static inline u64 rgx_read64(struct fugu_rgx_device *fdev, u32 off)
{
	return lo_hi_readq(fdev->rgx + off);
}

static inline void rgx_write64(struct fugu_rgx_device *fdev, u32 off, u64 val)
{
	lo_hi_writeq(val, fdev->rgx + off);
}

static int meta_sp_wait_ready(struct fugu_rgx_device *fdev)
{
	u32 mask = RGX_CR_META_SP_MSLVCTRL1_READY_EN |
		   RGX_CR_META_SP_MSLVCTRL1_GBLIDLE_EN;
	int i;

	for (i = 0; i < 20000; i++) {
		if ((rgx_read32(fdev, RGX_CR_META_SP_MSLVCTRL1) & mask) == mask)
			return 0;
		udelay(1);
	}
	return -ETIMEDOUT;
}

static int meta_sp_read32(struct fugu_rgx_device *fdev, u32 addr, u32 *out)
{
	int ret = meta_sp_wait_ready(fdev);

	if (ret)
		return ret;
	rgx_write32(fdev, RGX_CR_META_SP_MSLVCTRL0,
		    addr | RGX_CR_META_SP_MSLVCTRL0_RD_EN);
	(void)rgx_read32(fdev, RGX_CR_META_SP_MSLVCTRL0);
	ret = meta_sp_wait_ready(fdev);
	if (ret)
		return ret;
	*out = rgx_read32(fdev, RGX_CR_META_SP_MSLVDATAX);
	return 0;
}

static int meta_sp_write32(struct fugu_rgx_device *fdev, u32 addr, u32 val)
{
	int ret = meta_sp_wait_ready(fdev);

	if (ret)
		return ret;
	rgx_write32(fdev, RGX_CR_META_SP_MSLVCTRL0, addr);
	rgx_write32(fdev, RGX_CR_META_SP_MSLVDATAT, val);
	return meta_sp_wait_ready(fdev);
}

static int meta_core_reg_write(struct fugu_rgx_device *fdev, u32 core_reg, u32 val)
{
	int ret, i;
	u32 rq = 0;

	ret = meta_sp_write32(fdev, META_CR_TXUXXRXDT, val);
	if (ret)
		return ret;
	ret = meta_sp_write32(fdev, META_CR_TXUXXRXRQ, core_reg);
	if (ret)
		return ret;
	for (i = 0; i < 2000; i++) {
		ret = meta_sp_read32(fdev, META_CR_TXUXXRXRQ, &rq);
		if (ret)
			return ret;
		if (rq & META_CR_TXUXXRXRQ_DREADY_BIT)
			return 0;
		udelay(1);
	}
	return -ETIMEDOUT;
}

static void fugu_mmu_set_pte_locked(struct fugu_rgx_device *fdev,
				    u32 heap_page, u64 phys_addr, u64 flags)
{
	u32 pt_idx = heap_page >> 9;
	u32 pte_idx = heap_page & 0x1FFU;
	u64 *pt = page_address(fdev->pt_work_pages[pt_idx]);

	pt[pte_idx] = (phys_addr & 0x000000FFFFFFF000ULL) | flags;
}

static void fugu_mmu_flush_pts_locked(struct fugu_rgx_device *fdev,
				      u32 start_page, u32 npages)
{
	u32 pt_start, pt_end, i;

	if (!npages)
		return;
	pt_start = start_page >> 9;
	pt_end = (start_page + npages - 1U) >> 9;
	for (i = pt_start; i <= pt_end && i < FUGU_HEAP_PT_COUNT; i++)
		clflush_cache_range(page_address(fdev->pt_work_pages[i]), PAGE_SIZE);
	wmb();
}

static int fugu_gpu_soft_reset_locked(struct fugu_rgx_device *fdev);

int fugu_send_cmd_locked(struct fugu_rgx_device *fdev, u32 opcode,
			 u64 dev_vaddr, u32 arg0, u32 arg1)
{
	u32 widx, slot, seq;
	int i;

	if (!fdev->fw_running)
		return -ENODEV;

	seq = ++fdev->next_seq;
	if (unlikely(seq == 0U))
		seq = ++fdev->next_seq;

	widx = READ_ONCE(fdev->sh->kccb_write_idx);
	slot = widx & OPEN_ROGUE_KCCB_MASK;

	rgx_write32(fdev, RGX_CR_META_SP_MSLVIRQSTATUS, 0U);
	(void)rgx_read32(fdev, RGX_CR_META_SP_MSLVIRQSTATUS);

	fdev->sh->kccb[slot].opcode = opcode;
	fdev->sh->kccb[slot].seq = seq;
	fdev->sh->kccb[slot].dev_vaddr = dev_vaddr;
	fdev->sh->kccb[slot].arg0 = arg0;
	fdev->sh->kccb[slot].arg1 = arg1;
	wmb();

	WRITE_ONCE(fdev->sh->kccb_write_idx, widx + 1U);
	wmb();

	for (i = 0; i < 2000; i++) {
		if (READ_ONCE(fdev->sh->last_completed_seq) == seq)
			goto done;
		udelay(1);
	}
	for (i = 0; i < 30000; i++) {
		if (READ_ONCE(fdev->sh->last_completed_seq) == seq)
			goto done;
		usleep_range(15, 30);
	}

	dev_err(fdev->drm.dev,
		"KCCB timeout opcode=0x%x seq=%u fw_state=0x%x EV=0x%x CLK=0x%llx IDLE=0x%x ISP=0x%x PH=0x%x BIFRD=0x%x BIF0=0x%llx/0x%llx\n",
		opcode, seq, READ_ONCE(fdev->sh->fw_state),
		rgx_read32(fdev, RGX_CR_EVENT_STATUS),
		rgx_read64(fdev, RGX_CR_CLK_STATUS),
		rgx_read32(fdev, 0x03C8U),
		rgx_read32(fdev, 0x1038U),
		rgx_read32(fdev, 0x6010U),
		rgx_read32(fdev, 0x1320U),
		rgx_read64(fdev, RGX_CR_BIF_FAULT_BANK0_MMU_STATUS),
		rgx_read64(fdev, RGX_CR_BIF_FAULT_BANK0_REQ_STATUS));
	dev_err(fdev->drm.dev, "FW trace:\n%s\n", fdev->sh->trace_buf);
	if (!fdev->in_reset && opcode != OPEN_ROGUE_CMD_HALT)
		(void)fugu_gpu_soft_reset_locked(fdev);
	return -ETIMEDOUT;

done:
	if (unlikely(READ_ONCE(fdev->sh->last_cmd_status) != OPEN_ROGUE_STS_OK)) {
		u32 sts = READ_ONCE(fdev->sh->last_cmd_status);

		if (sts == OPEN_ROGUE_STS_PM_OOM)
			return -EIO;
		dev_err(fdev->drm.dev,
			"KCCB cmd 0x%x error 0x%08x (BIF_MMU=0x%llx BIF_REQ=0x%llx TLA=0x%llx)\n",
			opcode, sts,
			fdev->sh->last_bif_mmu_status,
			fdev->sh->last_bif_req_status,
			fdev->sh->last_tla_status);
		if (!fdev->in_reset && opcode != OPEN_ROGUE_CMD_HALT)
			(void)fugu_gpu_soft_reset_locked(fdev);
		return -EIO;
	}
	return 0;
}

static void fugu_write_paged_buf(struct page **pages, u32 num_pages, u32 offset,
				 const u8 *src, u32 len)
{
	while (len > 0) {
		u32 pg_idx = offset >> PAGE_SHIFT;
		u32 pg_off = offset & ~PAGE_MASK;
		u32 chunk = min_t(u32, len, PAGE_SIZE - pg_off);
		u8 *dst;

		if (pg_idx >= num_pages)
			break;
		dst = (u8 *)page_address(pages[pg_idx]) + pg_off;
		if (src) {
			memcpy(dst, src, chunk);
			src += chunk;
		} else {
			memset(dst, 0, chunk);
		}
		offset += chunk;
		len -= chunk;
	}
}

static void boot_conf_push(u32 **conf, u32 reg, u32 val)
{
	*(*conf)++ = reg;
	*(*conf)++ = val;
}

static int fugu_load_ldr_image(struct fugu_rgx_device *fdev,
			       const u8 *fw, size_t fw_size)
{
	const struct ldr_hdr *hdr = (const struct ldr_hdr *)fw;
	u32 *boot_conf;
	u32 off;

	if (fw_size < sizeof(*hdr) || hdr->dev_id != 0x01AA5500U)
		return -EINVAL;

	off = hdr->sl_data;
	while (off != 0xFFFFFFFFU && off + sizeof(struct ldr_l1) <= fw_size) {
		const struct ldr_l1 *l1 = (const struct ldr_l1 *)(fw + off);
		u16 cmd = l1->cmd;

		if (!(cmd & 0x0010U)) {
			switch (cmd & 0x000FU) {
			case 0x0000U: {
				u32 dst_vma = l1->cmd_data[0] & ~META_MEM_GLOBAL_RANGE_BIT;
				u32 l2_off = l1->cmd_data[1];
				const struct ldr_l2 *l2 = (const struct ldr_l2 *)(fw + l2_off);
				u32 pay_len = l2->length - 6U;

				if (dst_vma >= OPEN_ROGUE_META_CODE_ADDR &&
				    dst_vma + pay_len <= OPEN_ROGUE_META_CODE_ADDR + FW_CODE_PAGES * PAGE_SIZE) {
					fugu_write_paged_buf(fdev->code_pages, FW_CODE_PAGES,
							     dst_vma - OPEN_ROGUE_META_CODE_ADDR,
							     l2->data, pay_len);
				} else if (dst_vma >= OPEN_ROGUE_META_DATA_ADDR &&
					   dst_vma + pay_len <= OPEN_ROGUE_META_DATA_ADDR + FW_DATA_PAGES * PAGE_SIZE) {
					fugu_write_paged_buf(fdev->data_pages, FW_DATA_PAGES,
							     dst_vma - OPEN_ROGUE_META_DATA_ADDR,
							     l2->data, pay_len);
				} else {
					return -EINVAL;
				}
				break;
			}
			case 0x0004U: {
				u32 dst_vma = l1->cmd_data[0] & ~META_MEM_GLOBAL_RANGE_BIT;
				u32 zlen = l1->cmd_data[1];

				if (dst_vma >= OPEN_ROGUE_META_DATA_ADDR &&
				    dst_vma + zlen <= OPEN_ROGUE_META_DATA_ADDR + FW_DATA_PAGES * PAGE_SIZE) {
					fugu_write_paged_buf(fdev->data_pages, FW_DATA_PAGES,
							     dst_vma - OPEN_ROGUE_META_DATA_ADDR,
							     NULL, zlen);
				}
				break;
			}
			default:
				break;
			}
		}
		off = l1->next;
	}

	boot_conf = (u32 *)((u8 *)page_address(fdev->code_pages[0]) + 0x200U);
	boot_conf_push(&boot_conf, META_CR_SYSC_JTAG_THREAD, META_CR_SYSC_JTAG_PRIV_EN);

	boot_conf_push(&boot_conf, META_CR_MMCU_SEGMENT_BASE(1),
		       OPEN_ROGUE_META_DATA_ADDR | META_SEGMMU_ALLTHRS_WRITEABLE);
	boot_conf_push(&boot_conf, META_CR_MMCU_SEGMENT_LIMIT(1), 0x0001FFFFU);
	boot_conf_push(&boot_conf, META_CR_MMCU_SEGMENT_OUTA0(1),
		       (u32)(OPEN_ROGUE_DEVV_DATA_BASE & 0xFFFFFFFFULL));
	boot_conf_push(&boot_conf, META_CR_MMCU_SEGMENT_OUTA1(1),
		       (0x7U << 8) | (u32)(OPEN_ROGUE_DEVV_DATA_BASE >> 32));

	boot_conf_push(&boot_conf, META_CR_MMCU_SEGMENT_BASE(5),
		       (OPEN_ROGUE_META_DATA_ADDR | META_MEM_GLOBAL_RANGE_BIT) |
		       META_SEGMMU_ALLTHRS_WRITEABLE);
	boot_conf_push(&boot_conf, META_CR_MMCU_SEGMENT_LIMIT(5), 0x0001FFFFU);
	boot_conf_push(&boot_conf, META_CR_MMCU_SEGMENT_OUTA0(5),
		       (u32)(OPEN_ROGUE_DEVV_DATA_BASE & 0xFFFFFFFFULL));
	boot_conf_push(&boot_conf, META_CR_MMCU_SEGMENT_OUTA1(5),
		       (0x7U << 8) | (u32)(OPEN_ROGUE_DEVV_DATA_BASE >> 32));

	off = hdr->sl_data;
	while (off != 0xFFFFFFFFU && off + sizeof(struct ldr_l1) <= fw_size) {
		const struct ldr_l1 *l1 = (const struct ldr_l1 *)(fw + off);

		if (!(l1->cmd & 0x0010U) && (l1->cmd & 0x000FU) == 0x0005U) {
			const struct ldr_l2 *l2 = (const struct ldr_l2 *)(fw + l1->cmd_data[0]);
			u32 pay_len = l2->length - 6U;
			const u32 *words = (const u32 *)l2->data;
			u32 pos;

			for (pos = 0; pos + 12U <= pay_len; pos += 12U, words += 3) {
				if (words[0] == 2U)
					boot_conf_push(&boot_conf, words[1], words[2]);
			}
		}
		off = l1->next;
	}

	boot_conf_push(&boot_conf, META_CR_MMCU_LOCAL_EBCTRL,
		       META_CR_MMCU_LOCAL_EBCTRL_ICWIN | META_CR_MMCU_LOCAL_EBCTRL_DCWIN);
	boot_conf_push(&boot_conf, META_CR_SYSC_DCPART(0),
		       META_CR_SYSC_DCPARTX_CACHED_WR_EN | META_CR_SYSC_XCPARTX_FULL_CACHE);
	boot_conf_push(&boot_conf, META_CR_SYSC_DCPART(1), META_CR_SYSC_DCPARTX_CACHED_WR_EN);
	boot_conf_push(&boot_conf, META_CR_SYSC_DCPART(2), META_CR_SYSC_DCPARTX_CACHED_WR_EN);
	boot_conf_push(&boot_conf, META_CR_SYSC_DCPART(3), META_CR_SYSC_DCPARTX_CACHED_WR_EN);
	boot_conf_push(&boot_conf, META_CR_MMCU_DCACHE_CTRL, META_CR_MMCU_XCACHE_CTRL_HITS_EN);

	boot_conf_push(&boot_conf, META_CR_SYSC_ICPART(0), META_CR_SYSC_XCPARTX_FULL_CACHE);
	boot_conf_push(&boot_conf, META_CR_SYSC_ICPART(1), 0U);
	boot_conf_push(&boot_conf, META_CR_SYSC_ICPART(2), 0U);
	boot_conf_push(&boot_conf, META_CR_SYSC_ICPART(3), 0U);
	boot_conf_push(&boot_conf, META_CR_MMCU_ICACHE_CTRL, META_CR_MMCU_XCACHE_CTRL_HITS_EN);
	boot_conf_push(&boot_conf, META_EVT_CACHE_FLUSH, 0U);

	boot_conf_push(&boot_conf, 0U, 0U);
	boot_conf_push(&boot_conf, OPEN_ROGUE_META_SHARED_ADDR, 0U);
	return 0;
}

static int fugu_setup_mmu_and_fw(struct fugu_rgx_device *fdev)
{
	u32 *pc;
	u64 *pd_fw, *pd_work, *pd_zero, *pt_fw, *pt_zero;
	u32 pc_idx_fw = (u32)((OPEN_ROGUE_DEVV_CODE_BASE >> 30) & 0x3FFULL);
	u32 pc_idx_work = (u32)((OPEN_ROGUE_DEVV_WORK_BASE >> 30) & 0x3FFULL);
	u32 pd_idx_fw = (u32)((OPEN_ROGUE_DEVV_CODE_BASE >> 21) & 0x1FFULL);
	u64 boot_scan_pa = fdev->stolen_base ? (u64)fdev->stolen_base : (u64)scanout_phys;
	unsigned int i;
	int ret;

	fdev->pc_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	fdev->pd_fw_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	fdev->pd_work_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	fdev->pd_zero_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	fdev->pt_fw_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	fdev->pt_zero_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	if (!fdev->pc_page || !fdev->pd_fw_page || !fdev->pd_work_page ||
	    !fdev->pd_zero_page || !fdev->pt_fw_page || !fdev->pt_zero_page)
		return -ENOMEM;

	for (i = 0; i < FUGU_HEAP_PT_COUNT; i++) {
		fdev->pt_work_pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
		if (!fdev->pt_work_pages[i])
			return -ENOMEM;
	}

	for (i = 0; i < FW_CODE_PAGES; i++) {
		fdev->code_pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
		if (!fdev->code_pages[i])
			return -ENOMEM;
	}
	for (i = 0; i < FW_DATA_PAGES; i++) {
		fdev->data_pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
		if (!fdev->data_pages[i])
			return -ENOMEM;
	}

	fdev->sh_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	if (!fdev->sh_page)
		return -ENOMEM;
	fdev->sh = page_address(fdev->sh_page);
	fdev->sh_dma = page_to_phys(fdev->sh_page);
	if (set_memory_uc((unsigned long)fdev->sh, 1) == 0)
		fdev->sh_uc = true;

	fdev->job_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	if (!fdev->job_page)
		return -ENOMEM;
	fdev->job = page_address(fdev->job_page);
	fdev->job_dma = page_to_phys(fdev->job_page);
	if (set_memory_uc((unsigned long)fdev->job, 1) == 0)
		fdev->job_uc = true;

	fdev->csb_pages = alloc_pages(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32, FUGU_CSB_ORDER);
	if (!fdev->csb_pages)
		return -ENOMEM;
	fdev->csb_cpu = page_address(fdev->csb_pages);
	fdev->csb_dma = page_to_phys(fdev->csb_pages);

	pc = page_address(fdev->pc_page);
	pd_fw = page_address(fdev->pd_fw_page);
	pd_work = page_address(fdev->pd_work_page);
	pd_zero = page_address(fdev->pd_zero_page);
	pt_fw = page_address(fdev->pt_fw_page);
	pt_zero = page_address(fdev->pt_zero_page);

	pc[0] = ((u32)(page_to_phys(fdev->pd_zero_page) >> 12) << 4) | RGX_MMU_PCE_VALID;
	pc[pc_idx_work] = ((u32)(page_to_phys(fdev->pd_work_page) >> 12) << 4) | RGX_MMU_PCE_VALID;
	pc[pc_idx_fw] = ((u32)(page_to_phys(fdev->pd_fw_page) >> 12) << 4) | RGX_MMU_PCE_VALID;

	pd_zero[0] = (page_to_phys(fdev->pt_zero_page) & 0x000000FFFFFFF000ULL) | RGX_MMU_PDE_VALID;
	pd_fw[pd_idx_fw] = (page_to_phys(fdev->pt_fw_page) & 0x000000FFFFFFF000ULL) | RGX_MMU_PDE_VALID;
	for (i = 0; i < FUGU_HEAP_PT_COUNT; i++) {
		pd_work[i] = (page_to_phys(fdev->pt_work_pages[i]) & 0x000000FFFFFFF000ULL) |
			     RGX_MMU_PDE_VALID;
	}

	pt_zero[0] = ((fdev->csb_dma + FUGU_CSB_FENCE_OFF) & 0x000000FFFFFFF000ULL) |
		     RGX_MMU_PTE_VALID;

	for (i = 0; i < FW_CODE_PAGES; i++) {
		u32 idx = (u32)(((OPEN_ROGUE_DEVV_CODE_BASE + i * PAGE_SIZE) >> 12) & 0x1FFULL);

		pt_fw[idx] = (page_to_phys(fdev->code_pages[i]) & 0x000000FFFFFFF000ULL) |
			     RGX_MMU_PTE_VALID;
	}
	for (i = 0; i < FW_DATA_PAGES; i++) {
		u32 idx = (u32)(((OPEN_ROGUE_DEVV_DATA_BASE + i * PAGE_SIZE) >> 12) & 0x1FFULL);

		pt_fw[idx] = (page_to_phys(fdev->data_pages[i]) & 0x000000FFFFFFF000ULL) |
			     RGX_MMU_PTE_VALID;
	}
	{
		u32 sh_idx = (u32)(((OPEN_ROGUE_DEVV_DATA_BASE + OPEN_ROGUE_SHARED_DATA_OFF) >> 12) & 0x1FFULL);
		u32 job_idx = (u32)(((OPEN_ROGUE_DEVV_DATA_BASE + OPEN_ROGUE_JOB_DATA_OFF) >> 12) & 0x1FFULL);

		pt_fw[sh_idx] = (fdev->sh_dma & 0x000000FFFFFFF000ULL) |
				RGX_MMU_PTE_SLC_BYPASS | RGX_MMU_PTE_VALID;
		pt_fw[job_idx] = (fdev->job_dma & 0x000000FFFFFFF000ULL) |
				 RGX_MMU_PTE_SLC_BYPASS | RGX_MMU_PTE_VALID;
	}

	bitmap_zero(fdev->va_bitmap, FUGU_HEAP_PAGES);
	bitmap_set(fdev->va_bitmap, 0, FUGU_DYN_HEAP_START_PAGE);

	for (i = 0; i < FUGU_CSB_PAGES; i++)
		fugu_mmu_set_pte_locked(fdev, i, fdev->csb_dma + i * PAGE_SIZE, RGX_MMU_PTE_VALID);

	fdev->scanout_size = fdev->scanout_stride * fdev->scanout_height;
	fdev->scanout_npages = DIV_ROUND_UP(fdev->scanout_size, PAGE_SIZE);
	fdev->scanout_gpu_va = OPEN_ROGUE_DEVV_WORK_BASE +
			       ((u64)FUGU_SCANOUT_HEAP_PAGE << PAGE_SHIFT);
	fdev->active_scanout_gpu_va = fdev->scanout_gpu_va;
	fdev->active_scanout_size = fdev->scanout_size;

	for (i = 0; i < fdev->scanout_npages; i++) {
		fugu_mmu_set_pte_locked(fdev, FUGU_SCANOUT_HEAP_PAGE + i,
					boot_scan_pa + (u64)i * PAGE_SIZE,
					RGX_MMU_PTE_VALID);
	}

	ret = fugu_load_ldr_image(fdev, open_rogue_fw_ldr_blob,
				  sizeof(open_rogue_fw_ldr_blob));
	if (ret)
		return ret;

	clflush_cache_range(page_address(fdev->pc_page), PAGE_SIZE);
	clflush_cache_range(page_address(fdev->pd_fw_page), PAGE_SIZE);
	clflush_cache_range(page_address(fdev->pd_work_page), PAGE_SIZE);
	clflush_cache_range(page_address(fdev->pd_zero_page), PAGE_SIZE);
	clflush_cache_range(page_address(fdev->pt_fw_page), PAGE_SIZE);
	clflush_cache_range(page_address(fdev->pt_zero_page), PAGE_SIZE);
	for (i = 0; i < FUGU_HEAP_PT_COUNT; i++)
		clflush_cache_range(page_address(fdev->pt_work_pages[i]), PAGE_SIZE);
	for (i = 0; i < FW_CODE_PAGES; i++)
		clflush_cache_range(page_address(fdev->code_pages[i]), PAGE_SIZE);
	for (i = 0; i < FW_DATA_PAGES; i++)
		clflush_cache_range(page_address(fdev->data_pages[i]), PAGE_SIZE);
	clflush_cache_range(fdev->csb_cpu, FUGU_CSB_PAGES * PAGE_SIZE);
	wmb();

	return 0;
}

static u64 fugu_fw_read_cr64_locked(struct fugu_rgx_device *fdev, u32 off)
{
	if (fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_READ_RGX64, 0ULL, off, 0U) != 0)
		return ~0ULL;
	return ((u64)READ_ONCE(fdev->sh->last_result_hi) << 32) |
	       (u64)READ_ONCE(fdev->sh->last_result_lo);
}

static int fugu_init_3d_units_locked(struct fugu_rgx_device *fdev)
{
	u32 hs;
	u64 pds, usc;
	int ret;

	memset(&fdev->job->u.init_3d, 0, sizeof(fdev->job->u.init_3d));
	fdev->job->u.init_3d.pds_exec_base = FUGU_PVR_PDSCODEDATA_HEAP_BASE;
	fdev->job->u.init_3d.usc_exec_base = FUGU_PVR_USCCODE_HEAP_BASE;
	fdev->job->u.init_3d.tpu_filter_flags = 0U;
	wmb();

	ret = fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_INIT_3D, 0ULL, 0U, 0U);
	if (ret) {
		dev_err(fdev->drm.dev, "OPEN_ROGUE_CMD_INIT_3D failed (%d)\n", ret);
		return ret;
	}

	hs = READ_ONCE(fdev->sh->last_result_lo);
	pds = fugu_fw_read_cr64_locked(fdev, RGX_CR_PDS_EXEC_BASE);
	usc = fugu_fw_read_cr64_locked(fdev, RGX_CR_USC_EXEC_BASE_0);
	dev_info(fdev->drm.dev,
		 "PowerVR G6430 3D/Compute units initialized (hs=0x%x pds=0x%llx usc=0x%llx)\n",
		 hs, (unsigned long long)pds, (unsigned long long)usc);
	return 0;
}

static int fugu_boot_gpu(struct fugu_rgx_device *fdev)
{
	u64 pc_phys;
	int i, ret;

	ret = moorefield_gfx_power_up(fdev->wrapper);
	if (ret)
		return ret;

	rgx_write64(fdev, RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_ALL_NO_SLC);
	(void)rgx_read64(fdev, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(fdev, RGX_CR_SOFT_RESET,
		    RGX_CR_SOFT_RESET_ALL_NO_SLC ^ RGX_CR_SOFT_RESET_RASCALDUSTS_EN);
	(void)rgx_read64(fdev, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(fdev, RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_GARTEN_EN);
	(void)rgx_read64(fdev, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(fdev, RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_ON);
	rgx_write32(fdev, RGX_CR_SLC_CTRL_BYPASS,
		    RGX_CR_SLC_CTRL_BYPASS_BYP_CC_N_EN |
		    RGX_CR_SLC_CTRL_BYPASS_BYP_CC_EN);
	rgx_write32(fdev, RGX_CR_SLC_CTRL_MISC, 0x00200003U);
	rgx_write32(fdev, RGX_CR_SLC_CTRL_FLUSH_INVAL, RGX_CR_SLC_CTRL_FLUSH_INVAL_ALL);
	udelay(10);

	pc_phys = page_to_phys(fdev->pc_page) & 0x000000FFFFFFF000ULL;
	rgx_write64(fdev, RGX_CR_BIF_FAULT_READ,
		    (fdev->csb_dma + FUGU_CSB_FENCE_OFF) & 0x000000FFFFFFF000ULL);
	rgx_write64(fdev, RGX_CR_BIF_CAT_BASE0, pc_phys);
	rgx_write64(fdev, RGX_CR_BIF_CAT_BASE_INDEX, 0ULL);
	rgx_write32(fdev, RGX_CR_BIF_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	(void)rgx_read32(fdev, RGX_CR_BIF_CTRL_INVAL);
	udelay(10);

	rgx_write32(fdev, RGX_CR_META_BOOT, 0U);
	rgx_write64(fdev, RGX_CR_MTS_GARTEN_WRAPPER_CONFIG,
		    RGX_CR_MTS_GARTEN_IDLE_CTRL_META |
		    (7ULL << RGX_CR_MTS_GARTEN_FENCE_DM_SHIFT) |
		    (OPEN_ROGUE_DEVV_DATA_BASE & RGX_CR_MTS_GARTEN_FENCE_ADDR_MASK));
	udelay(10);

	rgx_write64(fdev, RGX_CR_SOFT_RESET, 0ULL);
	(void)rgx_read64(fdev, RGX_CR_SOFT_RESET);
	udelay(20);

	rgx_write32(fdev, RGX_CR_META_SP_MSLVIRQSTATUS, 0U);
	rgx_write32(fdev, RGX_CR_META_SP_MSLVIRQLEVEL, 0U);
	rgx_write32(fdev, RGX_CR_META_SP_MSLVIRQENABLE, RGX_CR_META_SP_MSLVIRQENABLE_EVENT0);

	ret = meta_sp_write32(fdev, META_CR_SYSC_JTAG_THREAD, META_CR_SYSC_JTAG_PRIV_EN);
	if (ret)
		goto err_pwrdown;

	meta_sp_write32(fdev, META_CR_T0PRIVEXT, 0x00000000U);
	meta_core_reg_write(fdev, META_COREREG_T0_SP, OPEN_ROGUE_META_STACK_BASE);
	meta_core_reg_write(fdev, META_COREREG_T0_PC, OPEN_ROGUE_META_BOOT_UNCACHED);
	meta_sp_write32(fdev, META_CR_T0ENABLE, 0x00000001U);

	for (i = 0; i < 100000; i++) {
		if (READ_ONCE(fdev->sh->fw_state) == OPEN_ROGUE_FW_STATE_READY) {
			u32 rlzd_mhz = 0;

			fdev->fw_running = true;
			if (gpu_freq_mhz >= 200U &&
			    moorefield_gfx_set_freq_mhz(gpu_freq_mhz, &rlzd_mhz) == 0)
				dev_info(fdev->drm.dev,
					 "PowerVR G6430 clock set to %u MHz (requested %u MHz)\n",
					 rlzd_mhz, gpu_freq_mhz);
			(void)fugu_init_3d_units_locked(fdev);
			return 0;
		}
		udelay(5);
	}

	dev_err(fdev->drm.dev, "META2 firmware failed to reach READY (state=0x%x)\n",
		READ_ONCE(fdev->sh->fw_state));
	ret = -ETIMEDOUT;

err_pwrdown:
	moorefield_gfx_power_down();
	return ret;
}

static int fugu_gpu_soft_reset_locked(struct fugu_rgx_device *fdev)
{
	u64 pc_phys;
	unsigned int p;
	int i, ret;

	fdev->in_reset = true;
	fdev->fw_running = false;
	fdev->gpu_resets++;

	/*
	 * Halt META2 & GPU engines in soft-reset and flush/invalidate the RGX
	 * SLC *before* zeroing fdev->sh / fdev->job so META2 cannot read
	 * partially zeroed KCCB slots and no dirty SLC lines overwrite DRAM.
	 */
	rgx_write64(fdev, RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_ON);
	(void)rgx_read32(fdev, RGX_CR_CLK_STATUS);
	rgx_write32(fdev, RGX_CR_SLC_CTRL_FLUSH_INVAL, RGX_CR_SLC_CTRL_FLUSH_INVAL_ALL);
	udelay(10);
	rgx_write64(fdev, RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_ALL_NO_SLC);
	(void)rgx_read64(fdev, RGX_CR_SOFT_RESET);
	udelay(15);

	/* Reload clean firmware code/data/bss image & reset shared KCCB page */
	memset(fdev->sh, 0, PAGE_SIZE);
	memset(fdev->job, 0, PAGE_SIZE);
	fdev->next_seq = 0U;
	(void)fugu_load_ldr_image(fdev, open_rogue_fw_ldr_blob,
				  sizeof(open_rogue_fw_ldr_blob));
	for (p = 0; p < FW_CODE_PAGES; p++)
		clflush_cache_range(page_address(fdev->code_pages[p]), PAGE_SIZE);
	for (p = 0; p < FW_DATA_PAGES; p++)
		clflush_cache_range(page_address(fdev->data_pages[p]), PAGE_SIZE);
	if (!fdev->sh_uc)
		clflush_cache_range(fdev->sh, PAGE_SIZE);
	if (!fdev->job_uc)
		clflush_cache_range(fdev->job, PAGE_SIZE);
	wmb();

	rgx_write64(fdev, RGX_CR_SOFT_RESET,
		    RGX_CR_SOFT_RESET_ALL_NO_SLC ^ RGX_CR_SOFT_RESET_RASCALDUSTS_EN);
	(void)rgx_read64(fdev, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(fdev, RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_GARTEN_EN);
	(void)rgx_read64(fdev, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(fdev, RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_ON);
	rgx_write32(fdev, RGX_CR_SLC_CTRL_BYPASS,
		    RGX_CR_SLC_CTRL_BYPASS_BYP_CC_N_EN |
		    RGX_CR_SLC_CTRL_BYPASS_BYP_CC_EN);
	rgx_write32(fdev, RGX_CR_SLC_CTRL_MISC, 0x00200003U);
	rgx_write32(fdev, RGX_CR_SLC_CTRL_FLUSH_INVAL, RGX_CR_SLC_CTRL_FLUSH_INVAL_ALL);
	udelay(10);

	pc_phys = page_to_phys(fdev->pc_page) & 0x000000FFFFFFF000ULL;
	rgx_write64(fdev, RGX_CR_BIF_FAULT_READ,
		    (fdev->csb_dma + FUGU_CSB_FENCE_OFF) & 0x000000FFFFFFF000ULL);
	rgx_write64(fdev, RGX_CR_BIF_CAT_BASE0, pc_phys);
	rgx_write64(fdev, RGX_CR_BIF_CAT_BASE_INDEX, 0ULL);
	rgx_write32(fdev, RGX_CR_BIF_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	rgx_write32(fdev, RGX_CR_BIFPM_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	(void)rgx_read32(fdev, RGX_CR_BIF_CTRL_INVAL);
	udelay(10);

	rgx_write32(fdev, RGX_CR_META_BOOT, 0U);
	rgx_write64(fdev, RGX_CR_MTS_GARTEN_WRAPPER_CONFIG,
		    RGX_CR_MTS_GARTEN_IDLE_CTRL_META |
		    (7ULL << RGX_CR_MTS_GARTEN_FENCE_DM_SHIFT) |
		    (OPEN_ROGUE_DEVV_DATA_BASE & RGX_CR_MTS_GARTEN_FENCE_ADDR_MASK));
	udelay(10);

	rgx_write64(fdev, RGX_CR_SOFT_RESET, 0ULL);
	(void)rgx_read64(fdev, RGX_CR_SOFT_RESET);
	udelay(20);

	rgx_write32(fdev, RGX_CR_META_SP_MSLVIRQSTATUS, 0U);
	rgx_write32(fdev, RGX_CR_META_SP_MSLVIRQLEVEL, 0U);
	rgx_write32(fdev, RGX_CR_META_SP_MSLVIRQENABLE, RGX_CR_META_SP_MSLVIRQENABLE_EVENT0);

	ret = meta_sp_write32(fdev, META_CR_SYSC_JTAG_THREAD, META_CR_SYSC_JTAG_PRIV_EN);
	if (ret) {
		fdev->in_reset = false;
		return ret;
	}

	meta_sp_write32(fdev, META_CR_T0PRIVEXT, 0x00000000U);
	meta_core_reg_write(fdev, META_COREREG_T0_SP, OPEN_ROGUE_META_STACK_BASE);
	meta_core_reg_write(fdev, META_COREREG_T0_PC, OPEN_ROGUE_META_BOOT_UNCACHED);
	meta_sp_write32(fdev, META_CR_T0ENABLE, 0x00000001U);

	for (i = 0; i < 100000; i++) {
		if (READ_ONCE(fdev->sh->fw_state) == OPEN_ROGUE_FW_STATE_READY) {
			fdev->fw_running = true;
			ret = fugu_init_3d_units_locked(fdev);
			fdev->in_reset = false;
			dev_warn(fdev->drm.dev,
				 "PowerVR G6430 soft-reset recovery #%llu complete (ret=%d)\n",
				 (unsigned long long)fdev->gpu_resets, ret);
			return ret;
		}
		udelay(5);
	}

	fdev->in_reset = false;
	dev_err(fdev->drm.dev, "PowerVR G6430 soft-reset recovery failed\n");
	return -ETIMEDOUT;
}

static void fugu_shutdown_gpu(struct fugu_rgx_device *fdev)
{
	mutex_lock(&fdev->hw_lock);
	if (fdev->fw_running) {
		(void)fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_HALT, 0ULL, 0U, 0U);
		udelay(50);
		fdev->fw_running = false;
	}
	if (fdev->rgx) {
		(void)meta_sp_write32(fdev, META_CR_T0ENABLE, 0U);
		rgx_write32(fdev, RGX_CR_META_SP_MSLVIRQSTATUS, 0U);
		rgx_write64(fdev, RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_AUTO);
	}
	moorefield_gfx_power_down();
	mutex_unlock(&fdev->hw_lock);
}

static void fugu_free_hw_resources(struct fugu_rgx_device *fdev)
{
	unsigned int i;

	fugu_gtt_fini(fdev);

	if (fdev->csb_pages)
		__free_pages(fdev->csb_pages, FUGU_CSB_ORDER);
	if (fdev->job_page) {
		if (fdev->job_uc)
			set_memory_wb((unsigned long)fdev->job, 1);
		__free_page(fdev->job_page);
	}
	if (fdev->sh_page) {
		if (fdev->sh_uc)
			set_memory_wb((unsigned long)fdev->sh, 1);
		__free_page(fdev->sh_page);
	}
	for (i = 0; i < FW_DATA_PAGES; i++)
		if (fdev->data_pages[i])
			__free_page(fdev->data_pages[i]);
	for (i = 0; i < FW_CODE_PAGES; i++)
		if (fdev->code_pages[i])
			__free_page(fdev->code_pages[i]);
	for (i = 0; i < FUGU_HEAP_PT_COUNT; i++)
		if (fdev->pt_work_pages[i])
			__free_page(fdev->pt_work_pages[i]);
	if (fdev->pt_zero_page)
		__free_page(fdev->pt_zero_page);
	if (fdev->pt_fw_page)
		__free_page(fdev->pt_fw_page);
	if (fdev->pd_zero_page)
		__free_page(fdev->pd_zero_page);
	if (fdev->pd_work_page)
		__free_page(fdev->pd_work_page);
	if (fdev->pd_fw_page)
		__free_page(fdev->pd_fw_page);
	if (fdev->pc_page)
		__free_page(fdev->pc_page);

	if (fdev->wrapper)
		iounmap(fdev->wrapper);
	if (fdev->rgx)
		iounmap(fdev->rgx);
	if (fdev->vdc)
		iounmap(fdev->vdc);
}

/*
 * Dual-MMU GEM Object Lifecycle (Mapped into both G6430 BIF MMU and PSB_GTT)
 */
static void fugu_gem_object_free(struct drm_gem_object *obj)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(obj->dev);
	struct fugu_gem_object *fbo = to_fugu_gem_obj(obj);
	u32 i;

	if (fbo->gpu_mapped) {
		mutex_lock(&fdev->mmu_lock);
		fugu_gtt_unmap_pages_locked(fdev, fbo->va_start_page, fbo->npages);
		for (i = 0; i < fbo->npages; i++)
			fugu_mmu_set_pte_locked(fdev, fbo->va_start_page + i, 0ULL, 0ULL);
		fugu_mmu_flush_pts_locked(fdev, fbo->va_start_page, fbo->npages);
		bitmap_clear(fdev->va_bitmap, fbo->va_start_page, fbo->npages);
		mutex_unlock(&fdev->mmu_lock);

		mutex_lock(&fdev->hw_lock);
		if (fdev->fw_running)
			(void)fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_MMU_FLUSH,
						   0ULL, 0U, 0U);
		mutex_unlock(&fdev->hw_lock);
		fbo->gpu_mapped = false;
	}

	if (fbo->gpu_pinned) {
		drm_gem_shmem_unpin(&fbo->base);
		fbo->gpu_pinned = false;
	}

	drm_gem_shmem_object_free(obj);
}

static const struct drm_gem_object_funcs fugu_gem_object_funcs = {
	.free = fugu_gem_object_free,
	.print_info = drm_gem_shmem_object_print_info,
	.pin = drm_gem_shmem_object_pin,
	.unpin = drm_gem_shmem_object_unpin,
	.get_sg_table = drm_gem_shmem_object_get_sg_table,
	.vmap = drm_gem_shmem_object_vmap,
	.vunmap = drm_gem_shmem_object_vunmap,
	.mmap = drm_gem_shmem_object_mmap,
	.vm_ops = &drm_gem_shmem_vm_ops,
};

static struct drm_gem_object *fugu_gem_create_object(struct drm_device *dev,
						     size_t size)
{
	struct fugu_gem_object *fbo;

	(void)dev;
	(void)size;
	fbo = kzalloc(sizeof(*fbo), GFP_KERNEL);
	if (!fbo)
		return ERR_PTR(-ENOMEM);

	fbo->base.base.funcs = &fugu_gem_object_funcs;
	return &fbo->base.base;
}

int fugu_gem_ensure_gtt_mapped(struct fugu_rgx_device *fdev,
			       struct fugu_gem_object *fbo)
{
	struct drm_gem_shmem_object *shmem = &fbo->base;
	unsigned long start_page;
	u32 i, npages;
	int ret;

	if (READ_ONCE(fbo->gpu_mapped))
		return 0;

	npages = (u32)(shmem->base.size >> PAGE_SHIFT);
	if (!npages)
		return -EINVAL;

	if (!fbo->gpu_pinned) {
		ret = drm_gem_shmem_pin(shmem);
		if (ret)
			return ret;
		fbo->gpu_pinned = true;
		fbo->npages = npages;
		if (!shmem->map_wc) {
			for (i = 0; i < npages; i++)
				clflush_cache_range(page_address(shmem->pages[i]), PAGE_SIZE);
		}
		wmb();
	}

	mutex_lock(&fdev->mmu_lock);
	if (fbo->gpu_mapped) {
		mutex_unlock(&fdev->mmu_lock);
		return 0;
	}
	start_page = bitmap_find_next_zero_area(fdev->va_bitmap, FUGU_HEAP_PAGES,
						FUGU_DYN_HEAP_START_PAGE, npages, 15UL);
	if (start_page >= FUGU_HEAP_PAGES) {
		mutex_unlock(&fdev->mmu_lock);
		return -ENOSPC;
	}

	bitmap_set(fdev->va_bitmap, start_page, npages);
	fbo->va_start_page = (u32)start_page;
	fbo->gtt_offset = (u32)start_page << PAGE_SHIFT;
	fbo->gpu_vaddr = OPEN_ROGUE_DEVV_WORK_BASE + ((u64)start_page << PAGE_SHIFT);

	for (i = 0; i < npages; i++) {
		u64 pa = page_to_phys(shmem->pages[i]);

		fugu_mmu_set_pte_locked(fdev, (u32)start_page + i, pa, RGX_MMU_PTE_VALID);
	}
	fugu_mmu_flush_pts_locked(fdev, (u32)start_page, npages);
	fugu_gtt_map_pages_locked(fdev, (u32)start_page, shmem->pages, npages);
	WRITE_ONCE(fbo->gpu_mapped, true);
	mutex_unlock(&fdev->mmu_lock);

	mutex_lock(&fdev->hw_lock);
	if (fdev->fw_running) {
		ret = fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_MMU_FLUSH, 0ULL, 0U, 0U);
		if (ret) {
			mutex_unlock(&fdev->hw_lock);
			return ret;
		}
	}
	mutex_unlock(&fdev->hw_lock);
	return 0;
}

static struct fugu_gem_object *fugu_gem_alloc_and_map(struct drm_device *dev,
						      size_t size, u32 flags)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(dev);
	struct drm_gem_shmem_object *shmem;
	struct fugu_gem_object *fbo;
	int ret;

	if (!size || size > (96ULL << 20))
		return ERR_PTR(-EINVAL);

	size = PAGE_ALIGN(size);
	shmem = drm_gem_shmem_create(dev, size);
	if (IS_ERR(shmem))
		return ERR_CAST(shmem);

	fbo = container_of(shmem, struct fugu_gem_object, base);
	if (flags & FUGU_GEM_FLAG_WC)
		shmem->map_wc = true;

	ret = fugu_gem_ensure_gtt_mapped(fdev, fbo);
	if (ret) {
		drm_gem_object_put(&shmem->base);
		return ERR_PTR(ret);
	}

	return fbo;
}

static int fugu_gem_dumb_create(struct drm_file *file, struct drm_device *dev,
				struct drm_mode_create_dumb *args)
{
	struct fugu_gem_object *fbo;
	u32 pitch, size;
	int ret;

	pitch = ALIGN(args->width * DIV_ROUND_UP(args->bpp, 8U), 64U);
	size = PAGE_ALIGN(pitch * args->height);

	fbo = fugu_gem_alloc_and_map(dev, size, FUGU_GEM_FLAG_WC);
	if (IS_ERR(fbo))
		return PTR_ERR(fbo);
	fbo->cpu_mapped = true;

	ret = drm_gem_handle_create(file, &fbo->base.base, &args->handle);
	drm_gem_object_put(&fbo->base.base);
	if (ret)
		return ret;

	args->pitch = pitch;
	args->size = size;
	return 0;
}

static u32 fugu_wait_vblank_internal(struct fugu_rgx_device *fdev, u32 timeout_us)
{
	u32 dsl_reg, prev_dsl, dsl = 0;
	u32 elapsed = 0;

	if (fdev->active_vdc_pipe > 2U || !fdev->vdc)
		return 0;

	if (!timeout_us || timeout_us > 50000U)
		timeout_us = 20000U;

	dsl_reg = MRFLD_PIPE_BASE(fdev->active_vdc_pipe) + MRFLD_PIPE_DSL_OFF;
	prev_dsl = readl(fdev->vdc + dsl_reg) & 0x1FFFU;
	if (prev_dsl >= fdev->scanout_height)
		return prev_dsl;

	while (elapsed < timeout_us) {
		dsl = readl(fdev->vdc + dsl_reg) & 0x1FFFU;
		if (dsl >= fdev->scanout_height || dsl < prev_dsl)
			return dsl;
		prev_dsl = dsl;
		if (fdev->scanout_height > 40U && dsl + 40U < fdev->scanout_height) {
			usleep_range(80, 140);
			elapsed += 110U;
		} else {
			udelay(10);
			elapsed += 10U;
		}
	}
	return dsl;
}

/*
 * Driver-Private 2D TLA & GEM IOCTLs
 */
static int fugu_ioctl_get_info(struct drm_device *dev, void *data,
			       struct drm_file *file_priv)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(dev);
	struct drm_fugu_get_info *info = data;

	(void)file_priv;
	memset(info, 0, sizeof(*info));
	info->abi_version = FUGU_RGX_DRM_ABI_VERSION;
	info->fw_state = READ_ONCE(fdev->sh->fw_state);
	info->hw_core_id_lo = READ_ONCE(fdev->sh->hw_core_id_lo);
	info->hw_core_id_hi = READ_ONCE(fdev->sh->hw_core_id_hi);
	info->hw_core_rev = READ_ONCE(fdev->sh->hw_core_rev_lo);
	info->hw_meta_id = READ_ONCE(fdev->sh->hw_meta_core_id);
	info->scanout_width = fdev->scanout_width;
	info->scanout_height = fdev->scanout_height;
	info->scanout_stride = fdev->scanout_stride;
	info->scanout_size = fdev->scanout_size;
	info->active_vdc_pipe = fdev->active_vdc_pipe;
	info->vblank_irqs = (u32)atomic_read(&fdev->vblank_irqs);
	info->tla_kicks_done = READ_ONCE(fdev->sh->tla_kicks_done);
	info->ops_submitted = READ_ONCE(fdev->total_ops_submitted);
	return 0;
}

static int fugu_ioctl_gem_create(struct drm_device *dev, void *data,
				 struct drm_file *file_priv)
{
	struct drm_fugu_gem_create *args = data;
	struct fugu_gem_object *fbo;
	int ret;

	if (args->flags & ~FUGU_GEM_FLAG_WC)
		return -EINVAL;

	fbo = fugu_gem_alloc_and_map(dev, args->size, args->flags);
	if (IS_ERR(fbo))
		return PTR_ERR(fbo);

	args->size = fbo->base.base.size;
	args->mmap_offset = drm_vma_node_offset_addr(&fbo->base.base.vma_node);
	args->gpu_vaddr = fbo->gpu_vaddr;

	ret = drm_gem_handle_create(file_priv, &fbo->base.base, &args->handle);
	drm_gem_object_put(&fbo->base.base);
	return ret;
}

static int fugu_ioctl_gem_mmap(struct drm_device *dev, void *data,
			       struct drm_file *file_priv)
{
	struct drm_fugu_gem_mmap *args = data;
	struct drm_gem_object *obj;

	(void)dev;
	obj = drm_gem_object_lookup(file_priv, args->handle);
	if (!obj)
		return -ENOENT;

	to_fugu_gem_obj(obj)->cpu_mapped = true;
	args->mmap_offset = drm_vma_node_offset_addr(&obj->vma_node);
	drm_gem_object_put(obj);
	return 0;
}

static int fugu_ioctl_gem_cpu_sync(struct drm_device *dev, void *data,
				   struct drm_file *file_priv)
{
	struct drm_fugu_gem_cpu_sync *args = data;
	struct drm_gem_object *obj;
	struct fugu_gem_object *fbo;
	u64 off, len, end;

	(void)dev;
	obj = drm_gem_object_lookup(file_priv, args->handle);
	if (!obj)
		return -ENOENT;

	fbo = to_fugu_gem_obj(obj);
	if (fbo->base.map_wc) {
		mb();
		drm_gem_object_put(obj);
		return 0;
	}

	off = args->offset;
	len = args->length ? args->length : (obj->size - min_t(u64, off, obj->size));
	if (off > obj->size || len > obj->size - off) {
		drm_gem_object_put(obj);
		return -EINVAL;
	}

	end = off + len;
	while (off < end) {
		u32 pg_idx = (u32)(off >> PAGE_SHIFT);
		u32 pg_off = (u32)(off & ~PAGE_MASK);
		u32 chunk = (u32)min_t(u64, end - off, PAGE_SIZE - pg_off);
		void *va = (u8 *)page_address(fbo->base.pages[pg_idx]) + pg_off;

		clflush_cache_range(va, chunk);
		off += chunk;
	}
	mb();

	drm_gem_object_put(obj);
	return 0;
}

static int fugu_ioctl_wait_vblank(struct drm_device *dev, void *data,
				  struct drm_file *file_priv)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(dev);
	struct drm_fugu_wait_vblank *args = data;

	(void)file_priv;
	args->scanline = fugu_wait_vblank_internal(fdev, args->timeout_us);
	return 0;
}

static u32 fugu_pixfmt_bpp(u32 fmt)
{
	switch (fmt) {
	case FUGU_PIXFMT_U8:
		return 1U;
	case FUGU_PIXFMT_RGB565:
		return 2U;
	case FUGU_PIXFMT_ARGB8888:
		return 4U;
	default:
		return 0U;
	}
}

struct fugu_bo_ref {
	u32 handle;
	struct drm_gem_object *obj;
	u64 gpu_va;
	u64 size;
};

static int fugu_resolve_surface(struct fugu_rgx_device *fdev,
				struct drm_file *file_priv,
				struct fugu_bo_ref *refs, u32 *num_refs,
				u32 max_refs, u32 handle,
				u64 *out_va, u64 *out_size)
{
	struct drm_gem_object *obj;
	struct fugu_gem_object *fbo;
	u32 i;

	if (handle == FUGU_HANDLE_SCANOUT) {
		*out_va = READ_ONCE(fdev->active_scanout_gpu_va);
		*out_size = READ_ONCE(fdev->active_scanout_size);
		return 0;
	}

	for (i = 0; i < *num_refs; i++) {
		if (refs[i].handle == handle) {
			*out_va = refs[i].gpu_va;
			*out_size = refs[i].size;
			return 0;
		}
	}

	if (*num_refs >= max_refs)
		return -E2BIG;

	obj = drm_gem_object_lookup(file_priv, handle);
	if (!obj)
		return -ENOENT;

	fbo = to_fugu_gem_obj(obj);
	if (!fbo->gpu_mapped) {
		drm_gem_object_put(obj);
		return -EINVAL;
	}

	refs[*num_refs].handle = handle;
	refs[*num_refs].obj = obj;
	refs[*num_refs].gpu_va = fbo->gpu_vaddr;
	refs[*num_refs].size = obj->size;
	(*num_refs)++;

	*out_va = fbo->gpu_vaddr;
	*out_size = obj->size;
	return 0;
}

static bool fugu_validate_rect_bounds(u64 bo_size, u32 offset, u32 stride,
				      u32 bpp, u32 x, u32 y, u32 w, u32 h)
{
	u64 row_bytes, last_row_end;

	if (!w || !h || w > 16384U || h > 16384U || x > 16384U || y > 16384U)
		return false;
	if ((offset & 63U) || !stride || (stride & 3U))
		return false;

	row_bytes = (u64)(x + w) * bpp;
	if (row_bytes > stride)
		return false;

	last_row_end = (u64)offset + (u64)(y + h - 1U) * stride + row_bytes;
	return last_row_end <= bo_size;
}

static int fugu_dispatch_csb_locked(struct fugu_rgx_device *fdev, u32 qwords,
				    u32 *kicks_sent)
{
	int ret;

	qwords = rogue_tla_emit_flush(fdev->csb_cpu, qwords);
	clflush_cache_range(fdev->csb_cpu, ALIGN(qwords * sizeof(u64), 64U));
	wmb();

	ret = fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_TLA_EXEC,
				   OPEN_ROGUE_DEVV_WORK_BASE, qwords,
				   OPEN_ROGUE_TLA_FLAG_QUIET);
	if (!ret)
		(*kicks_sent)++;
	return ret;
}

static int fugu_ioctl_tla_submit(struct drm_device *dev, void *data,
				 struct drm_file *file_priv)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(dev);
	struct drm_fugu_tla_submit *args = data;
	struct drm_fugu_2d_op *ops;
	struct fugu_bo_ref refs[16];
	u32 num_refs = 0, kicks_sent = 0, qwords = 0, num_written = 0, i;
	u64 written_vas[32];
	u64 cur_dst_va = ~0ULL, cur_src_va = ~0ULL;
	u32 cur_dst_stride = 0, cur_src_stride = 0, cur_dst_fmt = 0, cur_src_fmt = 0;
	bool need_inter_fence = false;
	int ret = 0;

	if (!args->num_ops || args->num_ops > FUGU_MAX_OPS_PER_SUBMIT)
		return -EINVAL;
	if (args->flags & ~FUGU_SUBMIT_WAIT_VBLANK)
		return -EINVAL;

	ops = memdup_user(u64_to_user_ptr(args->ops_ptr),
			  array_size(args->num_ops, sizeof(*ops)));
	if (IS_ERR(ops))
		return PTR_ERR(ops);

	if (args->flags & FUGU_SUBMIT_WAIT_VBLANK)
		(void)fugu_wait_vblank_internal(fdev, 20000U);

	mutex_lock(&fdev->hw_lock);

	for (i = 0; i < args->num_ops; i++) {
		const struct drm_fugu_2d_op *op = &ops[i];
		u32 bpp = fugu_pixfmt_bpp(op->fmt);
		u64 dst_bo_va = 0, dst_bo_sz = 0, dst_va;
		u64 src_bo_va = 0, src_bo_sz = 0, src_va = 0;

		if (!bpp) {
			ret = -EINVAL;
			goto out_unlock;
		}

		ret = fugu_resolve_surface(fdev, file_priv, refs, &num_refs,
					   ARRAY_SIZE(refs), op->dst_handle,
					   &dst_bo_va, &dst_bo_sz);
		if (ret)
			goto out_unlock;

		if (!fugu_validate_rect_bounds(dst_bo_sz, op->dst_offset,
					       op->dst_stride, bpp,
					       op->dst_x, op->dst_y, op->w, op->h)) {
			ret = -EINVAL;
			goto out_unlock;
		}
		dst_va = dst_bo_va + op->dst_offset;

		if (op->op == FUGU_2D_OP_BLIT) {
			ret = fugu_resolve_surface(fdev, file_priv, refs, &num_refs,
						   ARRAY_SIZE(refs), op->src_handle,
						   &src_bo_va, &src_bo_sz);
			if (ret)
				goto out_unlock;

			if (!fugu_validate_rect_bounds(src_bo_sz, op->src_offset,
						       op->src_stride, bpp,
						       op->src_x, op->src_y, op->w, op->h)) {
				ret = -EINVAL;
				goto out_unlock;
			}
			src_va = src_bo_va + op->src_offset;
		} else if (op->op != FUGU_2D_OP_FILL) {
			ret = -EINVAL;
			goto out_unlock;
		}

		{
			u16 def_rop = (op->op == FUGU_2D_OP_FILL)
				      ? ROGUE_TLA_ROP4_COPY_PAT
				      : ROGUE_TLA_ROP4_COPY_SRC;
			u16 rop = op->rop4 ? (u16)(op->rop4 & 0xFFFFU) : def_rop;
			u64 dst_dep = (((rop & 0xAAAAU) >> 1) != (rop & 0x5555U))
				      ? ROGUE_TLA_CTRL_DST_PRESENT : 0ULL;
			bool raw_hazard = false;
			u32 w_idx;

			if (qwords > 0) {
				for (w_idx = 0; w_idx < num_written; w_idx++) {
					if ((dst_dep && written_vas[w_idx] == dst_va) ||
					    (op->op == FUGU_2D_OP_BLIT &&
					     written_vas[w_idx] == src_va)) {
						raw_hazard = true;
						break;
					}
				}
				if (num_written >= ARRAY_SIZE(written_vas) &&
				    (dst_dep || op->op == FUGU_2D_OP_BLIT))
					raw_hazard = true;
			}

			if (raw_hazard || qwords + 11U > OPEN_ROGUE_TLA_MAX_QWORDS) {
				ret = fugu_dispatch_csb_locked(fdev, qwords, &kicks_sent);
				if (ret)
					goto out_unlock;
				qwords = 0;
				cur_dst_va = ~0ULL;
				cur_src_va = ~0ULL;
				need_inter_fence = false;
				num_written = 0;
			}

			if (need_inter_fence)
				qwords = rogue_tla_emit_fence(fdev->csb_cpu, qwords);

			if (dst_va != cur_dst_va || op->dst_stride != cur_dst_stride ||
			    op->fmt != cur_dst_fmt) {
				qwords = rogue_tla_emit_dst_surface(fdev->csb_cpu, qwords,
								    dst_va, op->dst_stride,
								    op->fmt);
				cur_dst_va = dst_va;
				cur_dst_stride = op->dst_stride;
				cur_dst_fmt = op->fmt;
			}

			if (op->op == FUGU_2D_OP_FILL) {
				fdev->csb_cpu[qwords++] = ROGUE_TLA_HDR_BLIT_CTRL |
							  ROGUE_TLA_CTRL_ROP_EN |
							  ROGUE_TLA_CTRL_FILL_EN |
							  dst_dep;
				fdev->csb_cpu[qwords++] = (((u64)op->color) << 16) | rop;
				fdev->csb_cpu[qwords++] = rogue_tla_pack_rect(op->dst_x, op->dst_y,
									      op->w, op->h);
			} else {
				int same = (dst_va == src_va);

				if (src_va != cur_src_va || op->src_stride != cur_src_stride ||
				    op->fmt != cur_src_fmt) {
					qwords = rogue_tla_emit_src_surface(fdev->csb_cpu, qwords,
									    src_va, op->src_stride,
									    op->fmt);
					cur_src_va = src_va;
					cur_src_stride = op->src_stride;
					cur_src_fmt = op->fmt;
				}

				if (rop == ROGUE_TLA_ROP4_COPY_SRC && !dst_dep) {
					qwords = rogue_tla_emit_copy_ordered(fdev->csb_cpu, qwords,
									     op->src_x, op->src_y,
									     op->dst_x, op->dst_y,
									     op->w, op->h, same);
				} else {
					u32 idx_before = qwords;

					qwords = rogue_tla_emit_copy_ordered(fdev->csb_cpu, qwords,
									     op->src_x, op->src_y,
									     op->dst_x, op->dst_y,
									     op->w, op->h, same);
					fdev->csb_cpu[idx_before + 1U] |= dst_dep;
					fdev->csb_cpu[idx_before + 2U] = (u64)rop;
				}
			}

			for (w_idx = 0; w_idx < num_written; w_idx++) {
				if (written_vas[w_idx] == dst_va)
					break;
			}
			if (w_idx == num_written && num_written < ARRAY_SIZE(written_vas))
				written_vas[num_written++] = dst_va;
		}
		need_inter_fence = true;
	}

	if (qwords > 0)
		ret = fugu_dispatch_csb_locked(fdev, qwords, &kicks_sent);

	if (!ret)
		fdev->total_ops_submitted += args->num_ops;

out_unlock:
	mutex_unlock(&fdev->hw_lock);

	for (i = 0; i < num_refs; i++)
		drm_gem_object_put(refs[i].obj);
	kfree(ops);

	args->kicks_sent = kicks_sent;
	return ret;
}

static const struct drm_ioctl_desc fugu_rgx_ioctls[] = {
	/* Standard upstream PowerVR DRM 3D/Compute UAPI (0x00..0x0D) */
	DRM_IOCTL_DEF_DRV(PVR_DEV_QUERY, fugu_pvr_ioctl_dev_query, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_CREATE_BO, fugu_pvr_ioctl_create_bo, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_GET_BO_MMAP_OFFSET, fugu_pvr_ioctl_get_bo_mmap_offset, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_CREATE_VM_CONTEXT, fugu_pvr_ioctl_create_vm_context, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_DESTROY_VM_CONTEXT, fugu_pvr_ioctl_destroy_vm_context, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_VM_MAP, fugu_pvr_ioctl_vm_map, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_VM_UNMAP, fugu_pvr_ioctl_vm_unmap, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_CREATE_CONTEXT, fugu_pvr_ioctl_create_context, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_DESTROY_CONTEXT, fugu_pvr_ioctl_destroy_context, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_CREATE_FREE_LIST, fugu_pvr_ioctl_create_free_list, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_DESTROY_FREE_LIST, fugu_pvr_ioctl_destroy_free_list, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_CREATE_HWRT_DATASET, fugu_pvr_ioctl_create_hwrt_dataset, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_DESTROY_HWRT_DATASET, fugu_pvr_ioctl_destroy_hwrt_dataset, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(PVR_SUBMIT_JOBS, fugu_pvr_ioctl_submit_jobs, DRM_RENDER_ALLOW),

	/* Private Fugu 2D TLA blitter & scanout UAPI (0x30..0x35) */
	DRM_IOCTL_DEF_DRV(FUGU_GET_INFO, fugu_ioctl_get_info, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(FUGU_GEM_CREATE, fugu_ioctl_gem_create, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(FUGU_GEM_MMAP, fugu_ioctl_gem_mmap, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(FUGU_GEM_CPU_SYNC, fugu_ioctl_gem_cpu_sync, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(FUGU_WAIT_VBLANK, fugu_ioctl_wait_vblank, DRM_RENDER_ALLOW),
	DRM_IOCTL_DEF_DRV(FUGU_TLA_SUBMIT, fugu_ioctl_tla_submit, DRM_RENDER_ALLOW),
};

DEFINE_DRM_GEM_FOPS(fugu_rgx_fops);

static const struct drm_driver fugu_rgx_drm_driver = {
	.driver_features = DRIVER_GEM | DRIVER_RENDER |
			   DRIVER_SYNCOBJ | DRIVER_SYNCOBJ_TIMELINE |
			   DRIVER_MODESET | DRIVER_ATOMIC,
	.open = fugu_pvr_open,
	.postclose = fugu_pvr_postclose,
	.gem_create_object = fugu_gem_create_object,
	.gem_prime_import = drm_gem_shmem_prime_import_no_map,
	.dumb_create = fugu_gem_dumb_create,
	DRM_FBDEV_SHMEM_DRIVER_OPS,
	.ioctls = fugu_rgx_ioctls,
	.num_ioctls = ARRAY_SIZE(fugu_rgx_ioctls),
	.fops = &fugu_rgx_fops,
	.name = DRIVER_NAME,
	.desc = DRIVER_DESC,
	.major = DRIVER_MAJOR,
	.minor = DRIVER_MINOR,
	.patchlevel = DRIVER_PATCHLEVEL,
};

static ssize_t gpu_freq_mhz_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	int mhz = moorefield_gfx_get_freq_mhz();

	(void)dev;
	(void)attr;
	if (mhz < 0)
		return mhz;
	return sysfs_emit(buf, "%d\n", mhz);
}

static ssize_t gpu_freq_mhz_store(struct device *dev,
				  struct device_attribute *attr,
				  const char *buf, size_t count)
{
	u32 req_mhz, rlzd_mhz = 0;
	int ret;

	struct pci_dev *pdev = to_pci_dev(dev);
	struct drm_device *ddev = pci_get_drvdata(pdev);
	struct fugu_rgx_device *fdev = ddev ? to_fugu_dev(ddev) : NULL;

	(void)attr;
	ret = kstrtou32(buf, 0, &req_mhz);
	if (ret)
		return ret;
	if (req_mhz < 200U || req_mhz > 533U)
		return -EINVAL;
	if (fdev)
		mutex_lock(&fdev->hw_lock);
	ret = moorefield_gfx_set_freq_mhz(req_mhz, &rlzd_mhz);
	if (fdev)
		mutex_unlock(&fdev->hw_lock);
	if (ret)
		return ret;
	gpu_freq_mhz = rlzd_mhz;
	return count;
}
static DEVICE_ATTR_RW(gpu_freq_mhz);

static ssize_t gpu_freq_available_show(struct device *dev,
				       struct device_attribute *attr, char *buf)
{
	(void)dev;
	(void)attr;
	return sysfs_emit(buf, "200 213 266 320 355 400 457 533\n");
}
static DEVICE_ATTR_RO(gpu_freq_available);

static struct attribute *fugu_rgx_sysfs_attrs[] = {
	&dev_attr_gpu_freq_mhz.attr,
	&dev_attr_gpu_freq_available.attr,
	NULL,
};

static const struct attribute_group fugu_rgx_sysfs_group = {
	.attrs = fugu_rgx_sysfs_attrs,
};

static void fugu_detect_vdc_pipe(struct fugu_rgx_device *fdev)
{
	u32 p;

	fdev->active_vdc_pipe = 0xFFU;
	fdev->scanout_width = scanout_width;
	fdev->scanout_height = scanout_height;
	fdev->scanout_stride = scanout_stride;

	for (p = 0; p < 3U; p++) {
		u32 conf = readl(fdev->vdc + MRFLD_PIPE_BASE(p) + MRFLD_PIPE_CONF_OFF);

		if (conf & MRFLD_PIPECONF_ENABLE) {
			u32 hw_stride = readl(fdev->vdc + MRFLD_PIPE_BASE(p) + MRFLD_DSP_STRIDE_OFF);

			fdev->active_vdc_pipe = p;
			if (hw_stride >= 256U && hw_stride <= 32768U)
				fdev->scanout_stride = hw_stride;
			break;
		}
	}
}

static int fugu_rgx_pci_probe(struct pci_dev *pdev,
			      const struct pci_device_id *ent)
{
	struct fugu_rgx_device *fdev;
	resource_size_t bar0;
	u32 bsm = 0, bgsm = 0;
	int ret;

	(void)ent;
	if (enable_kms) {
		pci_read_config_dword(pdev, MRFLD_PCI_BSM, &bsm);
		pci_read_config_dword(pdev, MRFLD_PCI_BGSM, &bgsm);
		bsm &= PAGE_MASK;
		bgsm &= PAGE_MASK;
		if (bsm && bgsm > bsm) {
			ret = aperture_remove_conflicting_devices(bsm, bgsm - bsm,
								  DRIVER_NAME);
			if (ret)
				return ret;
		}
	}

	fdev = devm_drm_dev_alloc(&pdev->dev, &fugu_rgx_drm_driver,
				  struct fugu_rgx_device, drm);
	if (IS_ERR(fdev))
		return PTR_ERR(fdev);

	if (!enable_kms)
		fdev->drm.driver_features &= ~(DRIVER_MODESET | DRIVER_ATOMIC);

	fdev->pdev = pdev;
	mutex_init(&fdev->hw_lock);
	mutex_init(&fdev->mmu_lock);
	spin_lock_init(&fdev->irq_lock);
	pci_set_drvdata(pdev, fdev);

	ret = pci_enable_device(pdev);
	if (ret)
		return ret;
	pci_set_master(pdev);

	bar0 = pci_resource_start(pdev, 0);
	fdev->vdc = ioremap(bar0 + MRFLD_VDC_OFFSET, MRFLD_VDC_FULL_SIZE);
	fdev->rgx = ioremap(bar0 + MRFLD_RGX_OFFSET, MRFLD_RGX_SIZE);
	fdev->wrapper = ioremap(bar0 + MRFLD_GFX_WRAPPER_OFFSET, MRFLD_GFX_WRAPPER_SIZE);
	if (!fdev->vdc || !fdev->rgx || !fdev->wrapper) {
		ret = -ENOMEM;
		goto err_free_hw;
	}

	fugu_detect_vdc_pipe(fdev);

	ret = fugu_gtt_init(fdev);
	if (ret)
		goto err_free_hw;

	ret = fugu_setup_mmu_and_fw(fdev);
	if (ret)
		goto err_free_hw;

	ret = fugu_boot_gpu(fdev);
	if (ret)
		goto err_free_hw;

	if (enable_kms) {
		ret = fugu_kms_init(fdev);
		if (ret)
			goto err_shutdown_gpu;
	}

	ret = drm_dev_register(&fdev->drm, 0);
	if (ret)
		goto err_kms_fini;

	if (sysfs_create_group(&pdev->dev.kobj, &fugu_rgx_sysfs_group))
		dev_warn(&pdev->dev, "failed to create GPU frequency sysfs attributes\n");

	if (enable_kms) {
		drm_client_setup(&fdev->drm, NULL);
		if (fdev->irq_registered) {
			int aud_ret = fugu_hdmi_audio_init(fdev);

			if (aud_ret)
				dev_warn(&pdev->dev,
					 "HDMI audio init skipped (%d)\n", aud_ret);
		}
	}

	dev_info(&pdev->dev,
		 "Moorefield KMS=%d + PowerVR G6430 2D/3D/Compute ready (CORE=0x%08x_%08x GTT@0x%llx stolen@0x%llx pipe=%u irq=%d)\n",
		 enable_kms, fdev->sh->hw_core_id_hi, fdev->sh->hw_core_id_lo,
		 (unsigned long long)fdev->gtt_phys_base,
		 (unsigned long long)fdev->stolen_base,
		 fdev->active_vdc_pipe, fdev->irq_registered ? fdev->irq : -1);
	return 0;

err_kms_fini:
	if (enable_kms)
		fugu_kms_fini(fdev);
err_shutdown_gpu:
	fugu_shutdown_gpu(fdev);
err_free_hw:
	fugu_free_hw_resources(fdev);
	return ret;
}

static void fugu_rgx_pci_remove(struct pci_dev *pdev)
{
	struct fugu_rgx_device *fdev = pci_get_drvdata(pdev);

	fugu_hdmi_audio_fini(fdev);
	sysfs_remove_group(&pdev->dev.kobj, &fugu_rgx_sysfs_group);
	drm_dev_unregister(&fdev->drm);
	if (enable_kms) {
		drm_atomic_helper_shutdown(&fdev->drm);
		fugu_kms_fini(fdev);
	}
	fugu_shutdown_gpu(fdev);
	fugu_free_hw_resources(fdev);
}

static void fugu_rgx_pci_shutdown(struct pci_dev *pdev)
{
	struct fugu_rgx_device *fdev = pci_get_drvdata(pdev);

	if (!fdev)
		return;
	fugu_hdmi_audio_fini(fdev);
	if (enable_kms) {
		drm_atomic_helper_shutdown(&fdev->drm);
		fugu_kms_fini(fdev);
	}
	fugu_shutdown_gpu(fdev);
}

static const struct pci_device_id fugu_rgx_pci_ids[] = {
	{ PCI_DEVICE(PCI_VENDOR_ID_INTEL_MRFLD, PCI_DEVICE_ID_MOOREFIELD_GX) },
	{ 0 }
};
MODULE_DEVICE_TABLE(pci, fugu_rgx_pci_ids);

static struct pci_driver fugu_rgx_pci_driver = {
	.name = DRIVER_NAME,
	.id_table = fugu_rgx_pci_ids,
	.probe = fugu_rgx_pci_probe,
	.remove = fugu_rgx_pci_remove,
	.shutdown = fugu_rgx_pci_shutdown,
};

module_pci_driver(fugu_rgx_pci_driver);

MODULE_LICENSE("Dual MIT/GPL");
MODULE_DESCRIPTION("Open-Source Moorefield Atomic KMS + PowerVR G6430 2D/3D/Compute DRM Driver");
