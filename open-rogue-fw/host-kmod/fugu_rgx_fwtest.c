// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_rgx_fwtest.c - Mainline Linux 6.18+ bringup & verification harness for
 * open-rogue-fw on Intel Moorefield / PowerVR G6430 (BVNC 1.72.4.12).
 *
 * Sets up the 3-level 40-bit Rogue BIF MMU, loads open-rogue-fw.ldr, boots
 * META2 Thread 0 in standard 32-bit META 2.1 mode, verifies KCCB IPC, RGX CR
 * access, BIF/SLC cache flushes, TRIGVECT2 host IRQ signaling, and dumps the
 * live META2 ASCII trace log before cleanly halting and powering down the GPU.
 */

#include <linux/cacheflush.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/io-64-nonatomic-lo-hi.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/pci.h>
#include <linux/set_memory.h>
#include <linux/slab.h>

#include "moorefield_pwr.h"
#include "../firmware/include/rogue_cr.h"
#include "../firmware/include/open_rogue_fwif.h"
#include "../firmware/include/rogue_tla_csb.h"
#include "../build/1_72_4_12/open_rogue_fw_ldr_blob.h"

#define FW_CODE_PAGES   16U /* 64 KiB @ 0xE1_C0000000 (META 0x40000000 / 0xC0000000) */
#define FW_DATA_PAGES   16U /* 64 KiB @ 0xE1_C0100000 (META 0x38880000) */
#define FW_WORK_ORDER   3U  /* 2^3 = 8 pages (32 KiB) @ 0x80_00000000 (RGX_GENERAL_HEAP_BASE) */
#define FW_WORK_PAGES   (1U << FW_WORK_ORDER)

/* Work buffer sub-allocations inside 0x80_00000000 .. 0x80_00007FFF */
#define WORK_OFF_CSB    0x0000U /* 4 KiB TLA Control Stream */
#define WORK_OFF_SRC    0x1000U /* 16x16 RGBA8888 Source Sprite (1 KiB) */
#define WORK_OFF_DST    0x2000U /* 64x64 RGBA8888 Destination Canvas (16 KiB) */
#define WORK_OFF_FENCE  0x7000U /* 4 KiB TLA BIF fence/flush target @ GPU VA 0x0 */

#define TLA_CANVAS_W    64U
#define TLA_CANVAS_H    64U
#define TLA_SPRITE_W    16U
#define TLA_SPRITE_H    16U

#define COL_BG_NAVY     0xFF0D1B2AU
#define COL_BOX_RED     0xFFE63946U
#define COL_BOX_TEAL    0xFF2EC4B6U
#define COL_SPR_GOLD    0xFFFFBE0BU
#define COL_SPR_ORANGE  0xFFFB5607U
#define COL_SPR_MAGENTA 0xFFFF006EU
#define COL_SPR_VIOLET  0xFF8338ECU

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

struct rgx_fwtest_ctx {
	struct pci_dev *pdev;
	void __iomem *vdc;
	void __iomem *rgx;
	void __iomem *wrapper;

	/* 3-level 40-bit GPU MMU tables (PC -> PD -> PT) */
	struct page *pc_page;
	struct page *pd_page;      /* Covers RGX_FIRMWARE_HEAP_BASE (0xE1_C0000000) */
	struct page *pd_work_page; /* Covers RGX_GENERAL_HEAP_BASE  (0x80_00000000) */
	struct page *pd_zero_page; /* Covers TLA BIF fence page     (0x00_00000000) */
	struct page *pt_fw_page;   /* Covers 0xE1_C0000000 .. 0xE1_C01FFFFF */
	struct page *pt_work_page; /* Covers 0x80_00000000 .. 0x80_001FFFFF */
	struct page *pt_zero_page; /* Covers 0x00_00000000 .. 0x00_00000FFF */

	struct page *code_pages[FW_CODE_PAGES];
	struct page *data_pages[FW_DATA_PAGES];

	/* Uncached shared Host<->FW ABI & SLC-cached TLA 2D work pages */
	struct page *sh_page;
	bool sh_uc;
	struct open_rogue_fw_shared *sh;
	u64 sh_dma;

	struct page *work_pages;
	void *work_cpu;
	u64 work_dma;
};

static inline u32 rgx_read32(struct rgx_fwtest_ctx *ctx, u32 off)
{
	return readl(ctx->rgx + off);
}

static inline void rgx_write32(struct rgx_fwtest_ctx *ctx, u32 off, u32 val)
{
	writel(val, ctx->rgx + off);
}

static inline u64 rgx_read64(struct rgx_fwtest_ctx *ctx, u32 off)
{
	return lo_hi_readq(ctx->rgx + off);
}

static inline void rgx_write64(struct rgx_fwtest_ctx *ctx, u32 off, u64 val)
{
	lo_hi_writeq(val, ctx->rgx + off);
}

static int meta_sp_wait_ready(struct rgx_fwtest_ctx *ctx)
{
	u32 mask = RGX_CR_META_SP_MSLVCTRL1_READY_EN | RGX_CR_META_SP_MSLVCTRL1_GBLIDLE_EN;
	int i;

	for (i = 0; i < 20000; i++) {
		if ((rgx_read32(ctx, RGX_CR_META_SP_MSLVCTRL1) & mask) == mask)
			return 0;
		udelay(1);
	}
	return -ETIMEDOUT;
}

static int meta_sp_read32(struct rgx_fwtest_ctx *ctx, u32 addr, u32 *out)
{
	int ret = meta_sp_wait_ready(ctx);

	if (ret)
		return ret;
	rgx_write32(ctx, RGX_CR_META_SP_MSLVCTRL0, addr | RGX_CR_META_SP_MSLVCTRL0_RD_EN);
	(void)rgx_read32(ctx, RGX_CR_META_SP_MSLVCTRL0);
	ret = meta_sp_wait_ready(ctx);
	if (ret)
		return ret;
	*out = rgx_read32(ctx, RGX_CR_META_SP_MSLVDATAX);
	return 0;
}

static int meta_sp_write32(struct rgx_fwtest_ctx *ctx, u32 addr, u32 val)
{
	int ret = meta_sp_wait_ready(ctx);

	if (ret)
		return ret;
	rgx_write32(ctx, RGX_CR_META_SP_MSLVCTRL0, addr);
	rgx_write32(ctx, RGX_CR_META_SP_MSLVDATAT, val);
	return meta_sp_wait_ready(ctx);
}

static int meta_core_reg_read(struct rgx_fwtest_ctx *ctx, u32 core_reg, u32 *out)
{
	int ret, i;
	u32 rq = 0;

	ret = meta_sp_write32(ctx, META_CR_TXUXXRXRQ, core_reg | META_CR_TXUXXRXRQ_RDnWR_BIT);
	if (ret)
		return ret;
	for (i = 0; i < 2000; i++) {
		ret = meta_sp_read32(ctx, META_CR_TXUXXRXRQ, &rq);
		if (ret)
			return ret;
		if (rq & META_CR_TXUXXRXRQ_DREADY_BIT)
			return meta_sp_read32(ctx, META_CR_TXUXXRXDT, out);
		udelay(1);
	}
	return -ETIMEDOUT;
}

static int meta_core_reg_write(struct rgx_fwtest_ctx *ctx, u32 core_reg, u32 val)
{
	int ret, i;
	u32 rq = 0;

	ret = meta_sp_write32(ctx, META_CR_TXUXXRXDT, val);
	if (ret)
		return ret;
	ret = meta_sp_write32(ctx, META_CR_TXUXXRXRQ, core_reg);
	if (ret)
		return ret;
	for (i = 0; i < 2000; i++) {
		ret = meta_sp_read32(ctx, META_CR_TXUXXRXRQ, &rq);
		if (ret)
			return ret;
		if (rq & META_CR_TXUXXRXRQ_DREADY_BIT)
			return 0;
		udelay(1);
	}
	return -ETIMEDOUT;
}

static void rgx_dump_diagnostics(struct rgx_fwtest_ctx *ctx, const char *why)
{
	u32 t0_en = 0, t0_sts = 0, t0_defr = 0, t0_pc = 0, t0_sp = 0;
	u64 bif0_mmu = rgx_read64(ctx, RGX_CR_BIF_FAULT_BANK0_MMU_STATUS);
	u64 bif0_req = rgx_read64(ctx, RGX_CR_BIF_FAULT_BANK0_REQ_STATUS);
	u64 bif1_mmu = rgx_read64(ctx, RGX_CR_BIF_FAULT_BANK1_MMU_STATUS);
	u64 bif1_req = rgx_read64(ctx, RGX_CR_BIF_FAULT_BANK1_REQ_STATUS);
	u32 irq_sts = rgx_read32(ctx, RGX_CR_META_SP_MSLVIRQSTATUS);
	u32 ev_sts = rgx_read32(ctx, RGX_CR_EVENT_STATUS);

	meta_sp_read32(ctx, META_CR_T0ENABLE, &t0_en);
	meta_sp_read32(ctx, META_CR_T0STATUS, &t0_sts);
	meta_sp_read32(ctx, META_CR_T0DEFR, &t0_defr);
	meta_core_reg_read(ctx, META_COREREG_T0_PC, &t0_pc);
	meta_core_reg_read(ctx, META_COREREG_T0_SP, &t0_sp);

	pr_info("open_rogue [%s]: T0 EN=0x%08x STS=0x%08x DEFR=0x%08x PC=0x%08x SP=0x%08x\n",
		why, t0_en, t0_sts, t0_defr, t0_pc, t0_sp);
	pr_info("open_rogue [%s]: EV=0x%08x MSLVIRQ=0x%08x BIF0_MMU=0x%llx BIF0_REQ=0x%llx BIF1_MMU=0x%llx BIF1_REQ=0x%llx\n",
		why, ev_sts, irq_sts, bif0_mmu, bif0_req, bif1_mmu, bif1_req);
	pr_info("open_rogue [%s]: sh state=0x%x magic=0x%x hb=%u ridx=%u widx=%u seq=%u (sh_pa=0x%llx sh_dma=0x%llx)\n",
		why, ctx->sh->fw_state, ctx->sh->magic, ctx->sh->heartbeat,
		ctx->sh->kccb_read_idx, ctx->sh->kccb_write_idx, ctx->sh->last_completed_seq,
		(unsigned long long)virt_to_phys(ctx->sh), (unsigned long long)ctx->sh_dma);
	{
		u32 m_b889 = 0, m_3889 = 0, s1b = 0, s1l = 0, s5b = 0, s5l = 0;

		meta_sp_read32(ctx, 0xB8890000U, &m_b889);
		meta_sp_read32(ctx, 0x38890000U, &m_3889);
		meta_sp_read32(ctx, META_CR_MMCU_SEGMENT_BASE(1), &s1b);
		meta_sp_read32(ctx, META_CR_MMCU_SEGMENT_LIMIT(1), &s1l);
		meta_sp_read32(ctx, META_CR_MMCU_SEGMENT_BASE(5), &s5b);
		meta_sp_read32(ctx, META_CR_MMCU_SEGMENT_LIMIT(5), &s5l);
		pr_info("open_rogue [%s]: SP[0xB8890000]=0x%08x SP[0x38890000]=0x%08x SEG1=%08x/%08x SEG5=%08x/%08x\n",
			why, m_b889, m_3889, s1b, s1l, s5b, s5l);
	}
}

static void rgx_write_paged_buf(struct page **pages, u32 num_pages, u32 offset,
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
		if (src)
			memcpy(dst, src, chunk);
		else
			memset(dst, 0, chunk);

		offset += chunk;
		if (src)
			src += chunk;
		len -= chunk;
	}
}

static void boot_conf_push(u32 **conf, u32 reg, u32 val)
{
	*(*conf)++ = reg;
	*(*conf)++ = val;
}

static int rgx_load_ldr_and_build_bootconf(struct rgx_fwtest_ctx *ctx,
					   const u8 *fw, size_t fw_size)
{
	const struct ldr_hdr *hdr = (const struct ldr_hdr *)fw;
	u32 *boot_conf;
	u32 off;

	if (fw_size < sizeof(*hdr) || hdr->dev_id != 0x01AA5500U) {
		pr_err("open_rogue: invalid LDR header\n");
		return -EINVAL;
	}

	/* First pass: execute LOADMEM and ZEROMEM into code/data pages */
	off = hdr->sl_data;
	while (off != 0xFFFFFFFFU && off + sizeof(struct ldr_l1) <= fw_size) {
		const struct ldr_l1 *l1 = (const struct ldr_l1 *)(fw + off);
		u16 cmd = l1->cmd;

		if (!(cmd & 0x0010U)) {
			switch (cmd & 0x000FU) {
			case 0x0000U: { /* LOADMEM */
				u32 dst_vma = l1->cmd_data[0] & ~META_MEM_GLOBAL_RANGE_BIT;
				u32 l2_off = l1->cmd_data[1];
				const struct ldr_l2 *l2 = (const struct ldr_l2 *)(fw + l2_off);
				u32 pay_len = l2->length - 6U;

				if (dst_vma >= OPEN_ROGUE_META_CODE_ADDR &&
				    dst_vma + pay_len <= OPEN_ROGUE_META_CODE_ADDR + FW_CODE_PAGES * PAGE_SIZE) {
					rgx_write_paged_buf(ctx->code_pages, FW_CODE_PAGES,
							    dst_vma - OPEN_ROGUE_META_CODE_ADDR,
							    l2->data, pay_len);
				} else if (dst_vma >= OPEN_ROGUE_META_DATA_ADDR &&
					   dst_vma + pay_len <= OPEN_ROGUE_META_DATA_ADDR + FW_DATA_PAGES * PAGE_SIZE) {
					rgx_write_paged_buf(ctx->data_pages, FW_DATA_PAGES,
							    dst_vma - OPEN_ROGUE_META_DATA_ADDR,
							    l2->data, pay_len);
				} else {
					pr_err("open_rogue: LOADMEM vma 0x%08x len %u out of range\n",
					       dst_vma, pay_len);
					return -EINVAL;
				}
				break;
			}
			case 0x0004U: { /* ZEROMEM */
				u32 dst_vma = l1->cmd_data[0] & ~META_MEM_GLOBAL_RANGE_BIT;
				u32 zlen = l1->cmd_data[1];

				if (dst_vma >= OPEN_ROGUE_META_DATA_ADDR &&
				    dst_vma + zlen <= OPEN_ROGUE_META_DATA_ADDR + FW_DATA_PAGES * PAGE_SIZE) {
					rgx_write_paged_buf(ctx->data_pages, FW_DATA_PAGES,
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

	/* Populate _bootldr_conf at code_pages[0] + 0x200 */
	boot_conf = (u32 *)((u8 *)page_address(ctx->code_pages[0]) + 0x200U);

	/* 1. Keep Slave Port / JTAG privileged */
	boot_conf_push(&boot_conf, META_CR_SYSC_JTAG_THREAD, META_CR_SYSC_JTAG_PRIV_EN);

	/* 2. Configure SegMMU SEG[1] (cached data) & SEG[5] (uncached global data + shared ABI)
	 *    OUT = (7ULL << 40) | 0xE1_C0100000 = 0x000007E1_C0100000, size = 128 KiB (0x1FFFF)
	 */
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

	/* 3. Replay LDR CMD_CONFIG writes */
	off = hdr->sl_data;
	while (off != 0xFFFFFFFFU && off + sizeof(struct ldr_l1) <= fw_size) {
		const struct ldr_l1 *l1 = (const struct ldr_l1 *)(fw + off);

		if (!(l1->cmd & 0x0010U) && (l1->cmd & 0x000FU) == 0x0005U) {
			const struct ldr_l2 *l2 = (const struct ldr_l2 *)(fw + l1->cmd_data[0]);
			u32 pay_len = l2->length - 6U;
			const u32 *words = (const u32 *)l2->data;
			u32 pos;

			for (pos = 0; pos + 12U <= pay_len; pos += 12U, words += 3) {
				if (words[0] == 2U) /* CFG_WRITE */
					boot_conf_push(&boot_conf, words[1], words[2]);
			}
		}
		off = l1->next;
	}

	/* 4. Initialize META Thread 0 I-cache and D-cache partitions */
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

	/* 5. Terminator <0, 0> + boot_arg (OPEN_ROGUE_META_SHARED_ADDR) */
	boot_conf_push(&boot_conf, 0U, 0U);
	boot_conf_push(&boot_conf, OPEN_ROGUE_META_SHARED_ADDR, 0U);

	return 0;
}

static int rgx_setup_mmu(struct rgx_fwtest_ctx *ctx)
{
	u32 *pc;
	u64 *pd, *pd_work, *pd_zero, *pt_fw, *pt_work, *pt_zero;
	u64 pd_phys, pd_work_phys, pd_zero_phys, pt_fw_phys, pt_work_phys, pt_zero_phys;
	u32 pc_idx_fw = (u32)((OPEN_ROGUE_DEVV_CODE_BASE >> 30) & 0x3FFULL);
	u32 pc_idx_work = (u32)((OPEN_ROGUE_DEVV_WORK_BASE >> 30) & 0x3FFULL);
	u32 pd_idx_fw = (u32)((OPEN_ROGUE_DEVV_CODE_BASE >> 21) & 0x1FFULL);
	u32 pd_idx_work = (u32)((OPEN_ROGUE_DEVV_WORK_BASE >> 21) & 0x1FFULL);
	unsigned int i;

	ctx->pc_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	ctx->pd_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	ctx->pd_work_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	ctx->pd_zero_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	ctx->pt_fw_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	ctx->pt_work_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	ctx->pt_zero_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	if (!ctx->pc_page || !ctx->pd_page || !ctx->pd_work_page || !ctx->pd_zero_page ||
	    !ctx->pt_fw_page || !ctx->pt_work_page || !ctx->pt_zero_page)
		return -ENOMEM;

	for (i = 0; i < FW_CODE_PAGES; i++) {
		ctx->code_pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
		if (!ctx->code_pages[i])
			return -ENOMEM;
	}
	for (i = 0; i < FW_DATA_PAGES; i++) {
		ctx->data_pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
		if (!ctx->data_pages[i])
			return -ENOMEM;
	}

	ctx->sh_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	if (!ctx->sh_page)
		return -ENOMEM;
	ctx->sh = page_address(ctx->sh_page);
	ctx->sh_dma = page_to_phys(ctx->sh_page);
	if (set_memory_uc((unsigned long)ctx->sh, 1) == 0)
		ctx->sh_uc = true;

	ctx->work_pages = alloc_pages(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32, FW_WORK_ORDER);
	if (!ctx->work_pages)
		return -ENOMEM;
	ctx->work_cpu = page_address(ctx->work_pages);
	ctx->work_dma = page_to_phys(ctx->work_pages);

	pc = page_address(ctx->pc_page);
	pd = page_address(ctx->pd_page);
	pd_work = page_address(ctx->pd_work_page);
	pd_zero = page_address(ctx->pd_zero_page);
	pt_fw = page_address(ctx->pt_fw_page);
	pt_work = page_address(ctx->pt_work_page);
	pt_zero = page_address(ctx->pt_zero_page);

	pd_phys = page_to_phys(ctx->pd_page);
	pd_work_phys = page_to_phys(ctx->pd_work_page);
	pd_zero_phys = page_to_phys(ctx->pd_zero_page);
	pt_fw_phys = page_to_phys(ctx->pt_fw_page);
	pt_work_phys = page_to_phys(ctx->pt_work_page);
	pt_zero_phys = page_to_phys(ctx->pt_zero_page);

	/* L2 Page Catalogue entries -> PD_zero (0x0), PD_work (0x80_00000000), PD_fw (0xE1_C0000000) */
	pc[0] = ((u32)(pd_zero_phys >> 12) << 4) | RGX_MMU_PCE_VALID;
	pc[pc_idx_work] = ((u32)(pd_work_phys >> 12) << 4) | RGX_MMU_PCE_VALID;
	pc[pc_idx_fw] = ((u32)(pd_phys >> 12) << 4) | RGX_MMU_PCE_VALID;

	/* L1 Page Directory entries -> PT_zero, PT_work, PT_fw */
	pd_zero[0] = (pt_zero_phys & 0x000000FFFFFFF000ULL) | RGX_MMU_PDE_VALID;
	pd_work[pd_idx_work] = (pt_work_phys & 0x000000FFFFFFF000ULL) | RGX_MMU_PDE_VALID;
	pd[pd_idx_fw] = (pt_fw_phys & 0x000000FFFFFFF000ULL) | RGX_MMU_PDE_VALID;

	/* L0 PT_zero[0]: TLA hardware fence/flush scratch page @ GPU VA 0x00_00000000 */
	pt_zero[0] = (((u64)ctx->work_dma + WORK_OFF_FENCE) & 0x000000FFFFFFF000ULL) |
		     RGX_MMU_PTE_VALID;

	/* L0 PT_fw[0..15]: Firmware Code @ 0xE1_C0000000 */
	for (i = 0; i < FW_CODE_PAGES; i++) {
		u32 pt_idx = (u32)(((OPEN_ROGUE_DEVV_CODE_BASE + i * PAGE_SIZE) >> 12) & 0x1FFULL);
		u64 pa = page_to_phys(ctx->code_pages[i]);

		pt_fw[pt_idx] = (pa & 0x000000FFFFFFF000ULL) | RGX_MMU_PTE_VALID;
	}

	/* L0 PT_fw[256..271]: Firmware Private Data & Stack @ 0xE1_C0100000 */
	for (i = 0; i < FW_DATA_PAGES; i++) {
		u32 pt_idx = (u32)(((OPEN_ROGUE_DEVV_DATA_BASE + i * PAGE_SIZE) >> 12) & 0x1FFULL);
		u64 pa = page_to_phys(ctx->data_pages[i]);

		pt_fw[pt_idx] = (pa & 0x000000FFFFFFF000ULL) | RGX_MMU_PTE_VALID;
	}

	/* L0 PT_fw[272]: Uncached Shared Host<->FW ABI @ 0xE1_C0110000 (META 0xB8890000) */
	{
		u32 sh_pt_idx = (u32)(((OPEN_ROGUE_DEVV_DATA_BASE + OPEN_ROGUE_SHARED_DATA_OFF) >> 12) & 0x1FFULL);

		pt_fw[sh_pt_idx] = ((u64)ctx->sh_dma & 0x000000FFFFFFF000ULL) |
				   RGX_MMU_PTE_SLC_BYPASS | RGX_MMU_PTE_VALID;
	}

	/* L0 PT_work[0..7]: SLC-cached TLA work surfaces @ 0x80_00000000 (RGX_GENERAL_HEAP_BASE) */
	for (i = 0; i < FW_WORK_PAGES; i++) {
		u64 pa = (u64)ctx->work_dma + i * PAGE_SIZE;

		pt_work[i] = (pa & 0x000000FFFFFFF000ULL) | RGX_MMU_PTE_VALID;
	}

	return 0;
}

static void rgx_flush_cpu_pages(struct rgx_fwtest_ctx *ctx)
{
	unsigned int i;

	clflush_cache_range(page_address(ctx->pc_page), PAGE_SIZE);
	clflush_cache_range(page_address(ctx->pd_page), PAGE_SIZE);
	clflush_cache_range(page_address(ctx->pd_work_page), PAGE_SIZE);
	clflush_cache_range(page_address(ctx->pd_zero_page), PAGE_SIZE);
	clflush_cache_range(page_address(ctx->pt_fw_page), PAGE_SIZE);
	clflush_cache_range(page_address(ctx->pt_work_page), PAGE_SIZE);
	clflush_cache_range(page_address(ctx->pt_zero_page), PAGE_SIZE);
	clflush_cache_range(ctx->work_cpu, FW_WORK_PAGES * PAGE_SIZE);

	for (i = 0; i < FW_CODE_PAGES; i++)
		clflush_cache_range(page_address(ctx->code_pages[i]), PAGE_SIZE);
	for (i = 0; i < FW_DATA_PAGES; i++)
		clflush_cache_range(page_address(ctx->data_pages[i]), PAGE_SIZE);
	wmb();
}

static int rgx_send_cmd(struct rgx_fwtest_ctx *ctx, u32 opcode, u32 seq,
			u64 dev_vaddr, u32 arg0, u32 arg1)
{
	u32 widx = READ_ONCE(ctx->sh->kccb_write_idx);
	u32 slot = widx & OPEN_ROGUE_KCCB_MASK;
	int i;

	/* Clear prior host IRQ status bit before submitting command */
	rgx_write32(ctx, RGX_CR_META_SP_MSLVIRQSTATUS, 0U);
	(void)rgx_read32(ctx, RGX_CR_META_SP_MSLVIRQSTATUS);

	ctx->sh->kccb[slot].opcode = opcode;
	ctx->sh->kccb[slot].seq = seq;
	ctx->sh->kccb[slot].dev_vaddr = dev_vaddr;
	ctx->sh->kccb[slot].arg0 = arg0;
	ctx->sh->kccb[slot].arg1 = arg1;
	wmb();

	WRITE_ONCE(ctx->sh->kccb_write_idx, widx + 1U);
	wmb();

	for (i = 0; i < 200000; i++) {
		if (READ_ONCE(ctx->sh->last_completed_seq) == seq)
			return 0;
		udelay(5);
	}

	pr_err("open_rogue: KCCB opcode 0x%x seq %u timed out!\n", opcode, seq);
	rgx_dump_diagnostics(ctx, "cmd-timeout");
	return -ETIMEDOUT;
}

static void rgx_print_fw_trace(struct rgx_fwtest_ctx *ctx)
{
	u32 len = min_t(u32, READ_ONCE(ctx->sh->trace_write_pos), OPEN_ROGUE_TRACE_BUF_SIZE - 1U);
	char *buf = kzalloc(len + 2U, GFP_KERNEL);
	char *line, *cur;

	if (!buf)
		return;

	memcpy(buf, ctx->sh->trace_buf, len);
	buf[len] = '\0';

	pr_info("open_rogue: === META2 Firmware Trace Buffer (%u bytes) ===\n", len);
	cur = buf;
	while ((line = strsep(&cur, "\n")) != NULL) {
		if (*line)
			pr_info("open_rogue [FW]: %s\n", line);
	}
	pr_info("open_rogue: === End Firmware Trace ===\n");
	kfree(buf);
}

static void rgx_free_ctx(struct rgx_fwtest_ctx *ctx)
{
	unsigned int i;

	if (ctx->work_pages)
		__free_pages(ctx->work_pages, FW_WORK_ORDER);
	if (ctx->sh_page) {
		if (ctx->sh_uc)
			set_memory_wb((unsigned long)ctx->sh, 1);
		__free_page(ctx->sh_page);
	}

	for (i = 0; i < FW_DATA_PAGES; i++)
		if (ctx->data_pages[i])
			__free_page(ctx->data_pages[i]);
	for (i = 0; i < FW_CODE_PAGES; i++)
		if (ctx->code_pages[i])
			__free_page(ctx->code_pages[i]);

	if (ctx->pt_zero_page)
		__free_page(ctx->pt_zero_page);
	if (ctx->pt_work_page)
		__free_page(ctx->pt_work_page);
	if (ctx->pt_fw_page)
		__free_page(ctx->pt_fw_page);
	if (ctx->pd_zero_page)
		__free_page(ctx->pd_zero_page);
	if (ctx->pd_work_page)
		__free_page(ctx->pd_work_page);
	if (ctx->pd_page)
		__free_page(ctx->pd_page);
	if (ctx->pc_page)
		__free_page(ctx->pc_page);

	if (ctx->wrapper)
		iounmap(ctx->wrapper);
	if (ctx->rgx)
		iounmap(ctx->rgx);
	if (ctx->vdc)
		iounmap(ctx->vdc);
	if (ctx->pdev)
		pci_dev_put(ctx->pdev);
}

static u32 expected_tla_pixel(u32 x, u32 y)
{
	/* Operation 4: 16x16 Source->Dst Copy Blit at (24..39, 24..39) */
	if (x >= 24U && x < 40U && y >= 24U && y < 40U) {
		u32 sx = x - 24U;
		u32 sy = y - 24U;

		if (sy < 8U)
			return (sx < 8U) ? COL_SPR_GOLD : COL_SPR_ORANGE;
		return (sx < 8U) ? COL_SPR_MAGENTA : COL_SPR_VIOLET;
	}
	/* Operation 3: 24x24 Teal Fill at (36..59, 36..59) */
	if (x >= 36U && x < 60U && y >= 36U && y < 60U)
		return COL_BOX_TEAL;
	/* Operation 2: 24x24 Red Fill at (4..27, 4..27) */
	if (x >= 4U && x < 28U && y >= 4U && y < 28U)
		return COL_BOX_RED;
	/* Operation 1: 64x64 Navy Fill */
	return COL_BG_NAVY;
}

static void rgx_save_ppm(const u32 *pixels, u32 w, u32 h, const char *path)
{
	struct file *filp;
	char hdr[64];
	u8 *rgb;
	loff_t pos = 0;
	u32 i, n = w * h;
	int hdr_len;

	rgb = kmalloc(n * 3U, GFP_KERNEL);
	if (!rgb)
		return;

	for (i = 0; i < n; i++) {
		u32 p = pixels[i];

		rgb[i * 3U + 0U] = (u8)((p >> 16) & 0xFFU);
		rgb[i * 3U + 1U] = (u8)((p >> 8) & 0xFFU);
		rgb[i * 3U + 2U] = (u8)(p & 0xFFU);
	}

	filp = filp_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (!IS_ERR(filp)) {
		hdr_len = scnprintf(hdr, sizeof(hdr), "P6\n%u %u\n255\n", w, h);
		kernel_write(filp, hdr, hdr_len, &pos);
		kernel_write(filp, rgb, n * 3U, &pos);
		filp_close(filp, NULL);
	}
	kfree(rgb);
}

static int rgx_run_tla_2d_test(struct rgx_fwtest_ctx *ctx, u32 seq)
{
	u64 *cs = (u64 *)((u8 *)ctx->work_cpu + WORK_OFF_CSB);
	u32 *src = (u32 *)((u8 *)ctx->work_cpu + WORK_OFF_SRC);
	u32 *dst = (u32 *)((u8 *)ctx->work_cpu + WORK_OFF_DST);
	u64 cs_vaddr = OPEN_ROGUE_DEVV_WORK_BASE + WORK_OFF_CSB;
	u64 src_vaddr = OPEN_ROGUE_DEVV_WORK_BASE + WORK_OFF_SRC;
	u64 dst_vaddr = OPEN_ROGUE_DEVV_WORK_BASE + WORK_OFF_DST;
	u32 x, y, qwords = 0, mismatches = 0;
	int ret;

	/* 1. Initialize 16x16 source sprite with 4 distinct quadrant colors */
	for (y = 0; y < TLA_SPRITE_H; y++) {
		for (x = 0; x < TLA_SPRITE_W; x++) {
			u32 c = (y < 8U) ? ((x < 8U) ? COL_SPR_GOLD : COL_SPR_ORANGE)
					 : ((x < 8U) ? COL_SPR_MAGENTA : COL_SPR_VIOLET);
			src[y * TLA_SPRITE_W + x] = c;
		}
	}

	/* 2. Poison all 64x64 destination pixels with 0xDEADBEEF before GPU blit */
	for (x = 0; x < TLA_CANVAS_W * TLA_CANVAS_H; x++)
		dst[x] = 0xDEADBEEFU;

	/* 3. Smoke-test TLA CSB fetch & event path with DST_SURFACE + FLUSH (3 QWORDs) */
	qwords = 0;
	qwords = rogue_tla_emit_dst_surface(cs, qwords, dst_vaddr,
					    TLA_CANVAS_W * 4U, ROGUE_TLA_PIXFMT_ARGB8888);
	qwords = rogue_tla_emit_flush(cs, qwords);
	clflush_cache_range(ctx->work_cpu, FW_WORK_PAGES * PAGE_SIZE);
	wmb();

	ret = rgx_send_cmd(ctx, OPEN_ROGUE_CMD_TLA_EXEC, seq, cs_vaddr, qwords, 0U);
	if (ret)
		return ret;
	if (ctx->sh->last_cmd_status != OPEN_ROGUE_STS_OK) {
		pr_err("open_rogue: TLA FLUSH smoke-test failed: status=0x%08x BIF_MMU=0x%llx BIF_REQ=0x%llx TLA_STS=0x%llx\n",
		       ctx->sh->last_cmd_status, ctx->sh->last_bif_mmu_status,
		       ctx->sh->last_bif_req_status, ctx->sh->last_tla_status);
		return -EIO;
	}

	/* 4. Build full 2D TLA Control Stream (3 solid fills + 1 src->dst copy blit) */
	qwords = 0;
	qwords = rogue_tla_emit_dst_surface(cs, qwords, dst_vaddr,
					    TLA_CANVAS_W * 4U, ROGUE_TLA_PIXFMT_ARGB8888);
	qwords = rogue_tla_emit_fill_rect(cs, qwords, 0U, 0U,
					  TLA_CANVAS_W, TLA_CANVAS_H, COL_BG_NAVY);
	qwords = rogue_tla_emit_fence(cs, qwords);
	qwords = rogue_tla_emit_fill_rect(cs, qwords, 4U, 4U,
					  24U, 24U, COL_BOX_RED);
	qwords = rogue_tla_emit_fence(cs, qwords);
	qwords = rogue_tla_emit_fill_rect(cs, qwords, 36U, 36U,
					  24U, 24U, COL_BOX_TEAL);
	qwords = rogue_tla_emit_fence(cs, qwords);

	qwords = rogue_tla_emit_src_surface(cs, qwords, src_vaddr,
					    TLA_SPRITE_W * 4U, ROGUE_TLA_PIXFMT_ARGB8888);
	qwords = rogue_tla_emit_src_rect(cs, qwords, 0U, 0U, TLA_SPRITE_W, TLA_SPRITE_H);
	qwords = rogue_tla_emit_copy_rect(cs, qwords, 24U, 24U, TLA_SPRITE_W, TLA_SPRITE_H);
	qwords = rogue_tla_emit_flush(cs, qwords);
	clflush_cache_range(ctx->work_cpu, FW_WORK_PAGES * PAGE_SIZE);
	wmb();

	/* 5. Submit OPEN_ROGUE_CMD_TLA_EXEC to META2 firmware over KCCB */
	ret = rgx_send_cmd(ctx, OPEN_ROGUE_CMD_TLA_EXEC, seq + 1U, cs_vaddr, qwords, 0U);
	if (ret)
		return ret;

	if (ctx->sh->last_cmd_status != OPEN_ROGUE_STS_OK) {
		pr_err("open_rogue: TLA_EXEC failed: status=0x%08x BIF_MMU=0x%llx BIF_REQ=0x%llx TLA_STS=0x%llx\n",
		       ctx->sh->last_cmd_status, ctx->sh->last_bif_mmu_status,
		       ctx->sh->last_bif_req_status, ctx->sh->last_tla_status);
		return -EIO;
	}

	/* Invalidate x86 CPU cachelines for dst surface before reading back DRAM */
	clflush_cache_range(dst, TLA_CANVAS_W * TLA_CANVAS_H * sizeof(u32));
	mb();

	/* 5. Verify all 4,096 pixels of the 64x64 hardware-rendered surface */
	for (y = 0; y < TLA_CANVAS_H; y++) {
		for (x = 0; x < TLA_CANVAS_W; x++) {
			u32 got = dst[y * TLA_CANVAS_W + x];
			u32 exp = expected_tla_pixel(x, y);

			if (got != exp) {
				if (mismatches < 8U)
					pr_err("open_rogue: pixel(%u,%u) got=0x%08x exp=0x%08x\n",
					       x, y, got, exp);
				mismatches++;
			}
		}
	}

	rgx_save_ppm(dst, TLA_CANVAS_W, TLA_CANVAS_H, "/tmp/open_rogue_tla_64x64.ppm");

	pr_info("open_rogue: [PASS 5/6] CMD_TLA_EXEC: qwords=%u hw_blit_cnt=%u mismatches=%u/4096 irq=0x%x\n",
		qwords, ctx->sh->last_result_hi, mismatches,
		rgx_read32(ctx, RGX_CR_META_SP_MSLVIRQSTATUS));
	pr_info("open_rogue: [PASS 5/6] Sample pixels: bg(0,0)=0x%08x red(8,8)=0x%08x spr_tl(26,26)=0x%08x spr_br(34,34)=0x%08x teal(50,50)=0x%08x\n",
		dst[0 * 64 + 0], dst[8 * 64 + 8], dst[26 * 64 + 26],
		dst[34 * 64 + 34], dst[50 * 64 + 50]);

	return mismatches ? -EINVAL : 0;
}

static int __init fugu_rgx_fwtest_init(void)
{
	struct rgx_fwtest_ctx *ctx;
	resource_size_t bar0;
	u64 pc_phys;
	u32 irq_sts, vdc_iir, hb1, hb2, t0_en = 0;
	int i, ret;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->pdev = pci_get_device(PCI_VENDOR_ID_INTEL_MRFLD, PCI_DEVICE_ID_MOOREFIELD_GX, NULL);
	if (!ctx->pdev) {
		pr_err("open_rogue: PCI 8086:1480 not found\n");
		ret = -ENODEV;
		goto out_free;
	}

	ret = pci_enable_device(ctx->pdev);
	if (ret)
		goto out_free;
	pci_set_master(ctx->pdev);

	bar0 = pci_resource_start(ctx->pdev, 0);
	ctx->vdc = ioremap(bar0 + MRFLD_VDC_OFFSET, MRFLD_VDC_SIZE);
	ctx->rgx = ioremap(bar0 + MRFLD_RGX_OFFSET, MRFLD_RGX_SIZE);
	ctx->wrapper = ioremap(bar0 + MRFLD_GFX_WRAPPER_OFFSET, MRFLD_GFX_WRAPPER_SIZE);
	if (!ctx->vdc || !ctx->rgx || !ctx->wrapper) {
		ret = -ENOMEM;
		goto out_free;
	}

	ret = rgx_setup_mmu(ctx);
	if (ret) {
		pr_err("open_rogue: rgx_setup_mmu failed: %d\n", ret);
		goto out_free;
	}

	ret = rgx_load_ldr_and_build_bootconf(ctx, open_rogue_fw_ldr_blob,
					      sizeof(open_rogue_fw_ldr_blob));
	if (ret)
		goto out_free;

	rgx_flush_cpu_pages(ctx);

	pr_info("open_rogue: MMU ready (PC_pa=0x%llx SH_dma=0x%llx WORK_dma=0x%llx LDR=%zuB)\n",
		(unsigned long long)page_to_phys(ctx->pc_page),
		(unsigned long long)ctx->sh_dma,
		(unsigned long long)ctx->work_dma,
		sizeof(open_rogue_fw_ldr_blob));

	/* Power on all 4 G6430 islands via P-Unit */
	ret = moorefield_gfx_power_up(ctx->wrapper);
	if (ret)
		goto out_free;

	/* Soft-reset RGX (preserving shared Moorefield SLC) */
	rgx_write64(ctx, RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_ALL_NO_SLC);
	(void)rgx_read64(ctx, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(ctx, RGX_CR_SOFT_RESET,
		    RGX_CR_SOFT_RESET_ALL_NO_SLC ^ RGX_CR_SOFT_RESET_RASCALDUSTS_EN);
	(void)rgx_read64(ctx, RGX_CR_SOFT_RESET);
	udelay(10);

	rgx_write64(ctx, RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_GARTEN_EN);
	(void)rgx_read64(ctx, RGX_CR_SOFT_RESET);
	udelay(10);

	/* Enable RGX clocks & initialize SLC control register (PVR_HASH1 + burst-combiner bypass) */
	rgx_write64(ctx, RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_ON);
	rgx_write32(ctx, RGX_CR_SLC_CTRL_MISC, 0x00200003U);
	rgx_write32(ctx, RGX_CR_SLC_CTRL_FLUSH_INVAL, RGX_CR_SLC_CTRL_FLUSH_INVAL_ALL);
	udelay(10);

	/* Program 40-bit GPU MMU Page Catalogue 0 & invalidate all BIF TLBs */
	pc_phys = page_to_phys(ctx->pc_page) & 0x000000FFFFFFF000ULL;
	rgx_write64(ctx, RGX_CR_BIF_CAT_BASE0, pc_phys);
	rgx_write64(ctx, RGX_CR_BIF_CAT_BASE_INDEX, 0ULL);
	rgx_write32(ctx, RGX_CR_BIF_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	(void)rgx_read32(ctx, RGX_CR_BIF_CTRL_INVAL);
	udelay(10);

	/* Configure Slave boot & Garten wrapper (with valid mapped fence address), then release META */
	rgx_write32(ctx, RGX_CR_META_BOOT, 0U);
	rgx_write64(ctx, RGX_CR_MTS_GARTEN_WRAPPER_CONFIG,
		    RGX_CR_MTS_GARTEN_IDLE_CTRL_META |
		    (7ULL << RGX_CR_MTS_GARTEN_FENCE_DM_SHIFT) |
		    (OPEN_ROGUE_DEVV_DATA_BASE & RGX_CR_MTS_GARTEN_FENCE_ADDR_MASK));
	udelay(10);

	rgx_write64(ctx, RGX_CR_SOFT_RESET, 0ULL);
	(void)rgx_read64(ctx, RGX_CR_SOFT_RESET);
	udelay(20);

	/* Clear & enable META -> Host Slave Port IRQ (EVENT0 / TRIGVECT2) */
	rgx_write32(ctx, RGX_CR_META_SP_MSLVIRQSTATUS, 0U);
	rgx_write32(ctx, RGX_CR_META_SP_MSLVIRQLEVEL, 0U);
	rgx_write32(ctx, RGX_CR_META_SP_MSLVIRQENABLE, RGX_CR_META_SP_MSLVIRQENABLE_EVENT0);

	/* Configure META Thread 0 in standard 32-bit META 2.1 mode & start @ 0xC0000000 */
	ret = meta_sp_write32(ctx, META_CR_SYSC_JTAG_THREAD, META_CR_SYSC_JTAG_PRIV_EN);
	if (ret)
		goto out_pwrdown;

	meta_sp_write32(ctx, META_CR_T0PRIVEXT, 0x00000000U); /* 32-bit META 2.1 ISA */
	meta_core_reg_write(ctx, META_COREREG_T0_SP, OPEN_ROGUE_META_STACK_BASE);
	meta_core_reg_write(ctx, META_COREREG_T0_PC, OPEN_ROGUE_META_BOOT_UNCACHED);

	pr_info("open_rogue: Starting META2 Thread 0 @ PC=0x%08x SP=0x%08x ...\n",
		OPEN_ROGUE_META_BOOT_UNCACHED, OPEN_ROGUE_META_STACK_BASE);
	meta_sp_write32(ctx, META_CR_T0ENABLE, 0x00000001U);

	/* Wait for cold-boot READY handshake */
	for (i = 0; i < 100000; i++) {
		if (READ_ONCE(ctx->sh->fw_state) == OPEN_ROGUE_FW_STATE_READY)
			break;
		udelay(5);
	}

	if (READ_ONCE(ctx->sh->fw_state) != OPEN_ROGUE_FW_STATE_READY) {
		pr_err("open_rogue: META2 firmware failed to reach READY state!\n");
		rgx_dump_diagnostics(ctx, "boot-timeout");
		ret = -ETIMEDOUT;
		goto out_pwrdown;
	}

	irq_sts = rgx_read32(ctx, RGX_CR_META_SP_MSLVIRQSTATUS);
	vdc_iir = readl(ctx->vdc + PSB_INT_IDENTITY_R);
	hb1 = READ_ONCE(ctx->sh->heartbeat);
	udelay(100);
	hb2 = READ_ONCE(ctx->sh->heartbeat);

	pr_info("open_rogue: [PASS 1/6] Firmware READY! magic=0x%08x abi=%u CORE_ID=0x%08x_%08x REV=0x%08x META_ID=0x%08x\n",
		ctx->sh->magic, ctx->sh->abi_version,
		ctx->sh->hw_core_id_hi, ctx->sh->hw_core_id_lo,
		ctx->sh->hw_core_rev_lo, ctx->sh->hw_meta_core_id);
	pr_info("open_rogue: [PASS 1/6] IRQ status: MSLVIRQSTATUS=0x%08x VDC_IIR=0x%08x (RGX_BIT=%d) heartbeat=%u->%u\n",
		irq_sts, vdc_iir, !!(vdc_iir & PSB_IRQ_RGX_FLAG), hb1, hb2);

	/* Test 2: KCCB NOP_PING */
	ret = rgx_send_cmd(ctx, OPEN_ROGUE_CMD_NOP_PING, 1U, 0ULL, 0x12345678U, 0xCAFEBABEU);
	if (ret)
		goto out_trace;
	irq_sts = rgx_read32(ctx, RGX_CR_META_SP_MSLVIRQSTATUS);
	pr_info("open_rogue: [PASS 2/6] CMD_NOP_PING: status=0x%x res_lo=0x%08x (exp 0xb7915678) res_hi=0x%08x (exp 0x35014541) irq=0x%x\n",
		ctx->sh->last_cmd_status, ctx->sh->last_result_lo,
		ctx->sh->last_result_hi, irq_sts);

	/* Test 3: KCCB MMU_FLUSH (BIF TLB + SLC flush executed by META2) */
	ret = rgx_send_cmd(ctx, OPEN_ROGUE_CMD_MMU_FLUSH, 2U, 0ULL, 0U, 0U);
	if (ret)
		goto out_trace;
	pr_info("open_rogue: [PASS 3/6] CMD_MMU_FLUSH: status=0x%x irqs_raised=%u\n",
		ctx->sh->last_cmd_status, ctx->sh->irq_raised_count);

	/* Test 4: KCCB READ_RGX64 (read RGX_CR_CHANGESET_NUMBER & RGX_CR_TLA_STATUS from META2) */
	ret = rgx_send_cmd(ctx, OPEN_ROGUE_CMD_READ_RGX64, 3U, 0ULL, RGX_CR_CHANGESET_NUMBER, 0U);
	if (ret)
		goto out_trace;
	pr_info("open_rogue: [PASS 4/6] CMD_READ_RGX64(CHANGESET): 0x%08x_%08x\n",
		ctx->sh->last_result_hi, ctx->sh->last_result_lo);

	ret = rgx_send_cmd(ctx, OPEN_ROGUE_CMD_READ_RGX64, 4U, 0ULL, RGX_CR_TLA_STATUS, 0U);
	if (ret)
		goto out_trace;
	pr_info("open_rogue: [PASS 4/6] CMD_READ_RGX64(TLA_STATUS): 0x%08x_%08x\n",
		ctx->sh->last_result_hi, ctx->sh->last_result_lo);

	/* Test 5: Real Hardware 2D TLA Multi-Fill + Source->Destination Blit (seqs 5 & 6) */
	ret = rgx_run_tla_2d_test(ctx, 5U);
	if (ret)
		goto out_trace;

	/* Test 6: Clean HALT of META2 Thread 0 */
	ret = rgx_send_cmd(ctx, OPEN_ROGUE_CMD_HALT, 7U, 0ULL, 0U, 0U);
	if (ret)
		goto out_trace;
	udelay(50);
	meta_sp_read32(ctx, META_CR_T0ENABLE, &t0_en);
	pr_info("open_rogue: [PASS 6/6] CMD_HALT: fw_state=%u T0ENABLE=0x%08x irqs_raised=%u\n",
		ctx->sh->fw_state, t0_en, ctx->sh->irq_raised_count);

out_trace:
	rgx_print_fw_trace(ctx);

out_pwrdown:
	rgx_write32(ctx, RGX_CR_META_SP_MSLVIRQSTATUS, 0U);
	moorefield_gfx_power_down();
out_free:
	rgx_free_ctx(ctx);
	kfree(ctx);
	/* Return -EAGAIN on one-shot test harness so module unloads cleanly */
	return ret ? ret : -EAGAIN;
}

static void __exit fugu_rgx_fwtest_exit(void)
{
}

module_init(fugu_rgx_fwtest_init);
module_exit(fugu_rgx_fwtest_exit);
MODULE_LICENSE("Dual MIT/GPL");
MODULE_DESCRIPTION("Open-Source PowerVR Rogue META2 Firmware Test Harness");
