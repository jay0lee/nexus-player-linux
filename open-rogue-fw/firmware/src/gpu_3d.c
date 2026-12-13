/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * gpu_3d.c - Clean-room PowerVR Rogue 3D / Compute / Transfer / PM firmware
 * execution engine for bare-metal META2 (MTP218, G6430 BVNC 1.72.4.12).
 */

#include "rogue_cr.h"
#include "open_rogue_fwif.h"
#include "meta_io.h"

void fw_puts(volatile struct open_rogue_fw_shared *sh, const char *s);
void fw_puthex32(volatile struct open_rogue_fw_shared *sh, fw_u32 val);
void fw_puthex64(volatile struct open_rogue_fw_shared *sh, fw_u64 val);
void fw_slc_flush_inval(void);
void fw_mmu_and_slc_flush(void);

#define FW_POLL_PULSE   64U
#define FW_POLL_SHORT   200000U
#define FW_POLL_JOB     4000000U

#define FW_DM_TA        0U
#define FW_DM_PIXEL     1U
#define FW_DM_COMPUTE   2U

static int fw_poll_cr32_clear(fw_u32 off, fw_u32 mask, fw_u32 limit)
{
	fw_u32 i;

	for (i = 0; i < limit; i++) {
		if ((rgx_cr_read32(off) & mask) == 0U)
			return 0;
	}
	return -1;
}

static int fw_poll_cr32_set(fw_u32 off, fw_u32 mask, fw_u32 limit)
{
	fw_u32 i;

	for (i = 0; i < limit; i++) {
		if ((rgx_cr_read32(off) & mask) == mask)
			return 0;
	}
	return -1;
}

static void fw_dm_finish_clocks_and_cache(void)
{
	rgx_cr_write32(RGX_CR_MCU_CACHE_FLUSH, 0x3FU);
	(void)fw_poll_cr32_clear(RGX_CR_MCU_CACHE_FLUSH, 0x3FU, FW_POLL_PULSE);
	(void)fw_poll_cr32_clear(RGX_CR_MCU_CACHE_STATUS, 0x3FU, FW_POLL_PULSE);
	fw_slc_flush_inval();
	rgx_cr_write64(RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_AUTO);
	meta_mb();
}

static void fw_bind_bif_dm(fw_u32 dm_shift, fw_u64 pc_phys)
{
	fw_u64 idx;
	fw_u64 slot = 0ULL;

	/*
	 * Force all RGX & Dust clocks ON while invalidating caches/TLBs and
	 * executing the job; auto-gating is restored when the job completes.
	 */
	rgx_cr_write64(RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_ON);
	(void)rgx_cr_read32(RGX_CR_CLK_STATUS);
	meta_mb();

	/*
	 * Flush & invalidate SLC before switching page catalogues so any
	 * CPU-updated PTEs/BOs in DRAM are fetched fresh (Series 6 SLC caches
	 * DM_MMU page-table lines as well as data lines).
	 */
	fw_slc_flush_inval();

	if (pc_phys != 0ULL) {
		rgx_cr_write64(RGX_CR_BIF_CAT_BASE1,
			       pc_phys & 0x000000FFFFFFF000ULL);
		slot = 1ULL;
	}

	idx = rgx_cr_read64(RGX_CR_BIF_CAT_BASE_INDEX);
	idx &= ~(0x7ULL << dm_shift);
	idx |= (slot << dm_shift);
	rgx_cr_write64(RGX_CR_BIF_CAT_BASE_INDEX, idx);

	rgx_cr_write32(RGX_CR_BIF_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	rgx_cr_write32(RGX_CR_BIFPM_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	(void)fw_poll_cr32_clear(RGX_CR_BIF_MMU_STATUS,
				 RGX_CR_BIF_MMU_STATUS_BUSY_EN,
				 FW_POLL_SHORT);

	/* Invalidate USC, PDS, TPU L0, and MCU L1 caches (clocks are ALL_ON) */
	rgx_cr_write32(RGX_CR_USC_CACHE_INVAL, 1U);
	rgx_cr_write32(RGX_CR_PDS_DM_INVAL, 0x7U);
	(void)fw_poll_cr32_clear(RGX_CR_PDS_DM_INVAL, 0x7U, FW_POLL_PULSE);
	rgx_cr_write32(RGX_CR_PDS_INVAL_CTRL, 0xFU);
	(void)fw_poll_cr32_clear(RGX_CR_PDS_INVAL_CTRL, 1U, FW_POLL_PULSE);
	rgx_cr_write32(RGX_CR_TPU_CACHE_INVAL,
		       rgx_cr_read32(RGX_CR_TPU_CACHE_INVAL) | 1U);
	(void)fw_poll_cr32_clear(RGX_CR_TPU_CACHE_INVAL, 1U, FW_POLL_PULSE);
	rgx_cr_write32(RGX_CR_MCU_CACHE_FLUSH, 0x3FU);
	(void)fw_poll_cr32_clear(RGX_CR_MCU_CACHE_FLUSH, 0x3FU, FW_POLL_PULSE);
	(void)fw_poll_cr32_clear(RGX_CR_MCU_CACHE_STATUS, 0x3FU, FW_POLL_PULSE);
	fw_slc_flush_inval();
	meta_mb();
}

static fw_u32 fw_wait_event(volatile struct open_rogue_fw_shared *sh,
			    volatile struct open_rogue_job_page *jp,
			    fw_u32 done_mask)
{
	fw_u32 i, ev = 0;

	for (i = 0; i < FW_POLL_JOB; i++) {
		ev = rgx_cr_read32(RGX_CR_EVENT_STATUS);
		if (ev & RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT) {
			jp->last_event_status = ev;
			rgx_cr_write32(RGX_CR_EVENT_CLEAR,
				       RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT);
			fw_puts(sh, "[open-rogue-fw] 3D MMU FAULT ev=0x");
			fw_puthex32(sh, ev);
			fw_puts(sh, "\n");
			return OPEN_ROGUE_STS_ERR_BIF_FAULT;
		}
		if (ev & done_mask) {
			jp->last_event_status = ev;
			return OPEN_ROGUE_STS_OK;
		}
	}

	jp->last_event_status = ev;
	fw_puts(sh, "[open-rogue-fw] 3D TIMEOUT want=0x");
	fw_puthex32(sh, done_mask);
	fw_puts(sh, " ev=0x");
	fw_puthex32(sh, ev);
	fw_puts(sh, "\n");
	return OPEN_ROGUE_STS_ERR_TIMEOUT;
}

fw_u32 fw_init_3d(volatile struct open_rogue_fw_shared *sh)
{
	volatile struct open_rogue_job_page *jp =
		(volatile struct open_rogue_job_page *)OPEN_ROGUE_META_JOB_ADDR;
	fw_u64 pds_base, usc_base, orig_pds_ctrl;
	fw_u32 filter_flags;
	int r_usc, r_te;

	/* Keep all clocks ON during 3D init and flush stale SLC job_page lines */
	rgx_cr_write64(RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_ON);
	(void)rgx_cr_read32(RGX_CR_CLK_STATUS);
	fw_slc_flush_inval();

	pds_base = jp->u.init_3d.pds_exec_base;
	usc_base = jp->u.init_3d.usc_exec_base;
	filter_flags = jp->u.init_3d.tpu_filter_flags;

	/* Power on both Dusts sequentially, waiting for POWER_COMPLETE on each */
	rgx_cr_write32(RGX_CR_EVENT_CLEAR, 0x00000C00U);
	rgx_cr_write32(0x0050U, 0x03U);
	rgx_cr_write32(0x0038U, 0x01U);
	(void)fw_poll_cr32_set(RGX_CR_EVENT_STATUS, 0x00000400U, FW_POLL_SHORT);
	rgx_cr_write32(RGX_CR_EVENT_CLEAR, 0x00000C00U);
	rgx_cr_write32(0x0038U, 0x03U);
	(void)fw_poll_cr32_set(RGX_CR_EVENT_STATUS, 0x00000400U, FW_POLL_SHORT);
	rgx_cr_write32(RGX_CR_EVENT_CLEAR, 0x00000C00U);

	/* Perf/phase reset pulse */
	rgx_cr_write32(0x6000U, 1U);
	rgx_cr_write32(0x6000U, 0U);

	/* Record Series 6 hardware reset value of PDS_CTRL (0x0600) */
	orig_pds_ctrl = rgx_cr_read64(0x0600U);

	/* PDS and USC execution bases (all 3 USC execution base pairs!) */
	rgx_cr_write64(RGX_CR_PDS_EXEC_BASE, pds_base);
	rgx_cr_write64(RGX_CR_USC_EXEC_BASE_0, usc_base);
	rgx_cr_write64(RGX_CR_USC_EXEC_BASE_1, usc_base);
	rgx_cr_write64(RGX_CR_USC_EXEC_BASE_2, usc_base);

	/*
	 * G6430 (BVNC 1.72.4.12) Common Store / PDS CSRM Partitioning:
	 * Total Common Store = 1280 * 16 = 20,480 dwords = 20 CSRM lines (0..19, 0x13)
	 *   - CSRM lines 0..11  (12 lines = 768*16 dwords, BRN44079 split): Coeffs & Shareds
	 *   - CSRM lines 12..19 (8 lines  = 8*1024 dwords): 8 USC Pixel Output Partitions
	 */
	rgx_cr_write32(0x18C0U, 0x009FC000U);
	rgx_cr_write32(0x18C8U, 0x009FC000U);
	rgx_cr_write32(0x18D0U, 0x009FC000U);
	rgx_cr_write32(0x18D8U, 0x009FC000U);
	rgx_cr_write32(0x18E0U, 0x009FC000U);

	rgx_cr_write64(0x0600U, (orig_pds_ctrl & 0x00000000FFFFFFFFULL) |
				0x0080000000000000ULL);
	rgx_cr_write32(RGX_CR_USC_OVERALLOC_TEMP, 0x00002000U);
	rgx_cr_write32(0x06D8U, 0U);
	rgx_cr_write32(0x0720U, 0x0000000FU);

	rgx_cr_write32(0x0640U, 0x8U);
	rgx_cr_write32(0x0698U, 0xAU);
	rgx_cr_write32(0x0630U, 0x1U);
	rgx_cr_write32(0x0658U, 0xAU);
	rgx_cr_write32(0x06C0U, 0xCU);
	rgx_cr_write32(0x0648U, 0x1U);
	rgx_cr_write32(0x0608U, 0x1U);

	rgx_cr_write32(0x18E8U, 0x13U);
	rgx_cr_write32(0x18F0U, 0x13U);
	rgx_cr_write32(0x18F8U, 0x13U);
	rgx_cr_write32(0x1900U, 0x13U);

	rgx_cr_write32(0x1498U, 1U);
	rgx_cr_write32(0x0700U, 3U);
	rgx_cr_write32(RGX_CR_PM_UNIT_INIT_DEFAULT, 5U);
	rgx_cr_write32(0x20F8U, 1U);
	rgx_cr_write32(0x2010U, 0U);
	rgx_cr_write32(0x2100U, 0U);
	rgx_cr_write32(0x13F8U, 7U);

	/* Unit init-done handshakes */
	rgx_cr_write32(RGX_CR_USC_INIT_HANDSHAKE, 1U);
	r_usc = fw_poll_cr32_clear(RGX_CR_USC_INIT_HANDSHAKE, 1U, FW_POLL_SHORT);

	rgx_cr_write32(RGX_CR_PDS_INIT0, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PDS_INIT0, 1U, FW_POLL_SHORT);
	rgx_cr_write32(RGX_CR_PDS_INIT1, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PDS_INIT1, 1U, FW_POLL_SHORT);

	rgx_cr_write32(RGX_CR_TE_INIT_HANDSHAKE, 1U);
	r_te = fw_poll_cr32_clear(RGX_CR_TE_INIT_HANDSHAKE, 1U, FW_POLL_SHORT);

	/* TPU, PBE & PPP defaults */
	rgx_cr_write32(RGX_CR_TPU_FILTER_FLAGS, filter_flags);
	rgx_cr_write32(0x1500U, 0x80U);
	rgx_cr_write32(0x1780U, 0x21U);
	rgx_cr_write32(0x1788U, 0x20U);
	rgx_cr_write32(0x178CU, 0x20U);
	rgx_cr_write64(RGX_CR_PPP_WCLAMP, 0x3089705F3089705FULL);

	/* Clear any stale events and return clocks to AUTO gating */
	rgx_cr_write32(RGX_CR_EVENT_CLEAR, 0xFFFFFFFFU);
	fw_mmu_and_slc_flush();
	rgx_cr_write64(RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_AUTO);

	sh->last_result_lo = ((fw_u32)(r_usc == 0) << 0) |
			     ((fw_u32)(r_te == 0) << 1);
	sh->last_result_hi = (fw_u32)orig_pds_ctrl;

	fw_puts(sh, "[open-rogue-fw] INIT_3D pds=0x");
	fw_puthex64(sh, pds_base);
	fw_puts(sh, " usc=0x");
	fw_puthex64(sh, usc_base);
	fw_puts(sh, " orig_pds_ctrl=0x");
	fw_puthex64(sh, orig_pds_ctrl);
	fw_puts(sh, " hs=0x");
	fw_puthex32(sh, sh->last_result_lo);
	fw_puts(sh, "\n");
	return OPEN_ROGUE_STS_OK;
}

void fw_deinit_3d(void)
{
	rgx_cr_write64(RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_ON);
	(void)rgx_cr_read32(RGX_CR_CLK_STATUS);
	fw_slc_flush_inval();

	/* Power down both Dusts cleanly before P-Unit gates RSCD */
	rgx_cr_write32(RGX_CR_EVENT_CLEAR, 0x00000C00U);
	rgx_cr_write32(0x0050U, 0x00U);
	rgx_cr_write32(0x0038U, 0x01U);
	meta_mb();
	rgx_cr_write32(0x0038U, 0x03U);
	(void)fw_poll_cr32_set(RGX_CR_EVENT_STATUS, 0x00000400U, FW_POLL_SHORT);
	rgx_cr_write32(RGX_CR_EVENT_CLEAR, 0x00000C00U);

	rgx_cr_write64(RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_AUTO);
	meta_mb();
}

fw_u32 fw_cdm_exec(volatile struct open_rogue_fw_shared *sh)
{
	volatile struct open_rogue_job_page *jp =
		(volatile struct open_rogue_job_page *)OPEN_ROGUE_META_JOB_ADDR;
	fw_u32 sts;

	fw_bind_bif_dm(RGX_CR_BIF_CAT_BASE_INDEX_CDM_SHIFT, jp->u.cdm.pc_phys);

	rgx_cr_write32(RGX_CR_EVENT_CLEAR,
		       RGX_CR_EVENT_STATUS_COMPUTE_DONE |
		       RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT);

	rgx_cr_write64(RGX_CR_CDM_CTRL_STREAM_BASE, jp->u.cdm.cdm_ctrl_stream_base);
	rgx_cr_write64(RGX_CR_TPU_BORDER_COLOUR_TABLE_CDM,
		       jp->u.cdm.tpu_border_colour_table);
	rgx_cr_write64(RGX_CR_CDM_CONTEXT_STATE_BASE,
		       jp->u.cdm.cdm_context_state_base);

	rgx_cr_write64(RGX_CR_CDM_CONTEXT_PDS0, jp->u.cdm.cdm_context_pds0);
	rgx_cr_write32(RGX_CR_CDM_CONTEXT_PDS1, (fw_u32)jp->u.cdm.cdm_context_pds1);
	rgx_cr_write64(RGX_CR_CDM_TERMINATE_PDS, jp->u.cdm.cdm_terminate_pds0);
	rgx_cr_write32(RGX_CR_CDM_TERMINATE_PDS1, (fw_u32)jp->u.cdm.cdm_terminate_pds1);
	meta_mb();

	/* Trigger CDM */
	rgx_cr_write32(RGX_CR_CDM_START, 1U);

	sts = fw_wait_event(sh, jp, RGX_CR_EVENT_STATUS_COMPUTE_DONE);
	if (sts == OPEN_ROGUE_STS_OK) {
		rgx_cr_write32(RGX_CR_EVENT_CLEAR, RGX_CR_EVENT_STATUS_COMPUTE_DONE);
		jp->jobs_done_cdm = jp->jobs_done_cdm + 1U;
	}
	fw_dm_finish_clocks_and_cache();
	return sts;
}

fw_u32 fw_tq3d_exec(volatile struct open_rogue_fw_shared *sh)
{
	volatile struct open_rogue_job_page *jp =
		(volatile struct open_rogue_job_page *)OPEN_ROGUE_META_JOB_ADDR;
	fw_u32 isp_render, isp_ctl, isp_aa;
	fw_u32 n, sts;

	fw_bind_bif_dm(RGX_CR_BIF_CAT_BASE_INDEX_PIXEL_SHIFT, jp->u.tq3d.pc_phys);

	isp_render = jp->u.tq3d.isp_render;
	isp_ctl = jp->u.tq3d.isp_ctl;
	isp_aa = jp->u.tq3d.isp_aa;

	rgx_cr_write32(RGX_CR_EVENT_CLEAR,
		       RGX_CR_EVENT_STATUS_PIXELBE_END |
		       0x00000010U | /* ISP_END_MACROTILE */
		       RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT);

	rgx_cr_write32(RGX_CR_ISP_BGOBJVALS, jp->u.tq3d.isp_bgobjvals);

	rgx_cr_write64(RGX_CR_PDS_BGRND0_BASE, jp->u.tq3d.pds_bgnd0_base);
	rgx_cr_write64(RGX_CR_PDS_BGRND1_BASE, jp->u.tq3d.pds_bgnd1_base);
	rgx_cr_write64(0x06B0U, 0ULL);
	rgx_cr_write64(RGX_CR_PDS_BGRND3_SIZEINFO, jp->u.tq3d.pds_bgnd3_sizeinfo);

	if ((isp_render & 3U) == 2U) {
		rgx_cr_write64(RGX_CR_ISP_MTILE_BASE, jp->u.tq3d.isp_mtile_base);
		rgx_cr_write32(RGX_CR_ISP_RGN, jp->u.tq3d.isp_rgn);
		rgx_cr_write32(RGX_CR_ISP_FAST2D_CFG, 0U);
		rgx_cr_write32(RGX_CR_ISP_FAST2D_CFG + 4U, 0xE4U);
	} else {
		rgx_cr_write64(RGX_CR_ISP_MTILE_BASE, 0ULL);
		rgx_cr_write32(RGX_CR_ISP_RGN, 0U);
		rgx_cr_write64(RGX_CR_ISP_FAST2D_CFG, 0ULL);
	}
	rgx_cr_write64(RGX_CR_ISP_SCISSOR_BASE, 0ULL);
	rgx_cr_write64(RGX_CR_ISP_DBIAS_BASE, 0ULL);
	rgx_cr_write64(RGX_CR_ISP_OCLQRY_BASE, 0ULL);

	rgx_cr_write32(RGX_CR_USC_PIXEL_OUTPUT_CTRL, jp->u.tq3d.usc_pixel_output_ctrl);
	for (n = 0; n < 4U; n++)
		rgx_cr_write32(RGX_CR_USC_CLEAR_REGISTER(n),
			       jp->u.tq3d.usc_clear_register[n]);

	rgx_cr_write32(RGX_CR_ISP_MTILE_SIZE, jp->u.tq3d.isp_mtile_size);
	rgx_cr_write32(RGX_CR_ISP_RENDER_ORIGIN, jp->u.tq3d.isp_render_origin);

	rgx_cr_write32(RGX_CR_ISP_CTL, isp_ctl);
	rgx_cr_write32(RGX_CR_ISP_AA, isp_aa);
	rgx_cr_write32(RGX_CR_ISP_GRIDOFFSET, 0U);
	if ((isp_aa & 3U) != 0U)
		rgx_cr_write64(RGX_CR_ISP_MULTISAMPLECTL, 0x8888888888888888ULL);

	rgx_cr_write64(RGX_CR_ISP_ZLSCTL, 0ULL);

	rgx_cr_write32(RGX_CR_EVENT_PIXEL_PDS_INFO, jp->u.tq3d.event_pixel_pds_info);
	rgx_cr_write32(RGX_CR_EVENT_PIXEL_PDS_CODE, jp->u.tq3d.event_pixel_pds_code);
	rgx_cr_write32(RGX_CR_EVENT_PIXEL_PDS_DATA, jp->u.tq3d.event_pixel_pds_data);

	for (n = 0; n < 3U; n++) {
		rgx_cr_write64(RGX_CR_PBE_WORD0_MRT(n), jp->u.tq3d.pbe_word[n][0]);
		rgx_cr_write64(RGX_CR_PBE_WORD1_MRT(n), jp->u.tq3d.pbe_word[n][1]);
	}

	/* Suppress PM_3D_MEM_FREE on TQ_3D transfers */
	rgx_cr_write32(RGX_CR_PM_3D_MEM_FREE_ENABLE, 0U);
	meta_mb();

	/* ISP_RENDER immediately before ISP_START_RENDER */
	rgx_cr_write32(RGX_CR_ISP_RENDER, isp_render);
	meta_mb();
	rgx_cr_write32(RGX_CR_ISP_START_RENDER, 1U);

	sts = fw_wait_event(sh, jp, RGX_CR_EVENT_STATUS_PIXELBE_END);
	if (sts == OPEN_ROGUE_STS_OK) {
		(void)fw_poll_cr32_set(RGX_CR_ISP_STATUS, 0x1U, FW_POLL_PULSE);
		(void)fw_poll_cr32_clear(RGX_CR_ISP_STATUS, 0x2U, FW_POLL_PULSE);
		rgx_cr_write32(RGX_CR_EVENT_CLEAR,
			       RGX_CR_EVENT_STATUS_PIXELBE_END | 0x00000010U);
		rgx_cr_write32(RGX_CR_ISP_RENDER, 0U);
		jp->jobs_done_tq3d = jp->jobs_done_tq3d + 1U;
	}
	fw_dm_finish_clocks_and_cache();
	return sts;
}

static void fw_pm_handshakes(void)
{
	rgx_cr_write32(RGX_CR_PM_HANDSHAKE0, 1U);
	(void)fw_poll_cr32_set(RGX_CR_PM_HANDSHAKE0, 1U, FW_POLL_PULSE);
	rgx_cr_write32(RGX_CR_PM_HANDSHAKE1, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PM_HANDSHAKE1, 1U, FW_POLL_PULSE);
}

static void fw_pm_load_ctx0(const volatile struct open_rogue_pm_state *pm)
{
	/* Local freelist -> PM ctx 0 */
	rgx_cr_write64(RGX_CR_PM_LFL0_BASE, pm->local_fl_base);
	rgx_cr_write32(RGX_CR_PM_LFL0_STACK_LO, 0U);
	rgx_cr_write32(RGX_CR_PM_LFL0_STACK_HI, pm->local_fl_sp);
	rgx_cr_write32(RGX_CR_PM_LFL0_PB_STAGE, pm->local_fl_pb_pages);
	rgx_cr_write32(RGX_CR_PM_LFL0_MMU_STAGE, pm->local_fl_mmu_pages);
	rgx_cr_write32(RGX_CR_PM_LFL0_LOAD, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PM_LFL0_LOAD, 1U, FW_POLL_PULSE);

	/* Global freelist -> PM ctx 0 */
	if (pm->global_fl_base != 0ULL) {
		rgx_cr_write64(RGX_CR_PM_GFL0_BASE, pm->global_fl_base);
		rgx_cr_write32(RGX_CR_PM_GFL0_SP_STAGE, pm->global_fl_sp);
		rgx_cr_write32(RGX_CR_PM_GFL0_PB_STAGE, pm->global_fl_pb_pages);
		rgx_cr_write32(RGX_CR_PM_GFL0_MMU_STAGE, pm->global_fl_mmu_pages);
		rgx_cr_write32(RGX_CR_PM_GFL0_LOAD, 1U);
		(void)fw_poll_cr32_clear(RGX_CR_PM_GFL0_LOAD, 1U, FW_POLL_PULSE);
	}

	/* Macrotile array, VHeap, MLIST0, PB mode, ctx flags */
	rgx_cr_write64(RGX_CR_PM_MTILE_ARRAY,
		       pm->mtile_array_addr ? pm->mtile_array_addr :
					      0x0000008000000000ULL);
	rgx_cr_write64(RGX_CR_PM_VHEAP_TABLE, pm->vheap_table_addr);
	rgx_cr_write64(RGX_CR_PM_MLIST0_BASE, pm->mlist_addr);
	rgx_cr_write32(RGX_CR_PM_CONTEXT_PB_BASE, pm->shared_pb ? 0U : 3U);
	rgx_cr_write32(RGX_CR_PM_CTX_LOAD_FLAGS0, 0x00000100U);
	rgx_cr_write32(RGX_CR_PM_CTX_LOAD_FLAGS1, 0x00000001U);

	/* Load ALIST/MLIST stack pointers */
	rgx_cr_write64(RGX_CR_PM_ALIST_SP_LOAD_VAL, pm->alist_sp);
	rgx_cr_write32(RGX_CR_PM_ALIST_SP_LOAD, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PM_ALIST_SP_LOAD, 1U, FW_POLL_PULSE);

	rgx_cr_write64(RGX_CR_PM_MLIST_SP_LOAD_VAL, pm->mlist_sp);
	rgx_cr_write32(RGX_CR_PM_MLIST_SP_LOAD, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PM_MLIST_SP_LOAD, 1U, FW_POLL_PULSE);

	/* PM catalogues for ctx 0 (0 on first kick -> allocated fresh by PM) */
	rgx_cr_write64(RGX_CR_BIF_PM_CAT_BASE_VCE0, pm->pm_cat_base_vce);
	rgx_cr_write64(RGX_CR_BIF_PM_CAT_BASE_TE0, pm->pm_cat_base_te);
	rgx_cr_write64(RGX_CR_BIF_PM_CAT_BASE_ALIST0, pm->pm_cat_base_alist);
	rgx_cr_write32(RGX_CR_BIF_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	rgx_cr_write32(RGX_CR_BIFPM_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	(void)fw_poll_cr32_clear(RGX_CR_BIF_MMU_STATUS,
				 RGX_CR_BIF_MMU_STATUS_BUSY_EN,
				 FW_POLL_SHORT);
	meta_mb();
	fw_pm_handshakes();
}

static void fw_pm_save_ctx0(volatile struct open_rogue_pm_state *out)
{
	/* Commit Series 6 PM context 0 on-chip Virtual Heap Table to DRAM */
	rgx_cr_write32(RGX_CR_PM_VHEAP_STORE, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PM_VHEAP_STORE, 1U, FW_POLL_PULSE);
	meta_mb();

	out->local_fl_sp = rgx_cr_read32(RGX_CR_PM_LFL0_SP_LIVE);
	out->local_fl_pb_pages = rgx_cr_read32(RGX_CR_PM_LFL0_PB_LIVE);
	out->local_fl_mmu_pages = rgx_cr_read32(RGX_CR_PM_LFL0_MMU_LIVE);
	out->global_fl_sp = rgx_cr_read32(RGX_CR_PM_GFL0_SP_LIVE);
	out->global_fl_pb_pages = rgx_cr_read32(RGX_CR_PM_GFL0_PB_LIVE);
	out->global_fl_mmu_pages = rgx_cr_read32(RGX_CR_PM_GFL0_MMU_LIVE);
	out->alist_sp = rgx_cr_read64(RGX_CR_PM_ALIST0_SP_LIVE);
	out->mlist_sp = rgx_cr_read64(RGX_CR_PM_MLIST0_SP_LIVE);
	out->pm_cat_base_vce = rgx_cr_read64(RGX_CR_BIF_PM_CAT_BASE_VCE0);
	out->pm_cat_base_te = rgx_cr_read64(RGX_CR_BIF_PM_CAT_BASE_TE0);
	out->pm_cat_base_alist = rgx_cr_read64(RGX_CR_BIF_PM_CAT_BASE_ALIST0);
}

static void fw_pm_load_ctx1(const volatile struct open_rogue_pm_state *pm)
{
	fw_u64 lfl1_stack = ((fw_u64)pm->local_fl_sp) << 22;

	/* Local freelist -> PM ctx 1 */
	rgx_cr_write64(RGX_CR_PM_LFL1_BASE, pm->local_fl_base);
	rgx_cr_write64(RGX_CR_PM_LFL1_STACK, lfl1_stack);
	rgx_cr_write32(RGX_CR_PM_LFL1_PB_STAGE, pm->local_fl_pb_pages);
	rgx_cr_write32(RGX_CR_PM_LFL1_MMU_STAGE, pm->local_fl_mmu_pages);
	rgx_cr_write32(RGX_CR_PM_LFL1_LOAD, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PM_LFL1_LOAD, 1U, FW_POLL_PULSE);

	/* Global freelist -> PM ctx 1 */
	if (pm->global_fl_base != 0ULL) {
		rgx_cr_write64(RGX_CR_PM_GFL1_BASE, pm->global_fl_base);
		rgx_cr_write32(RGX_CR_PM_GFL1_SP_STAGE, pm->global_fl_sp);
		rgx_cr_write32(RGX_CR_PM_GFL1_PB_STAGE, pm->global_fl_pb_pages);
		rgx_cr_write32(RGX_CR_PM_GFL1_MMU_STAGE, pm->global_fl_mmu_pages);
		rgx_cr_write32(RGX_CR_PM_GFL1_LOAD, 1U);
		(void)fw_poll_cr32_clear(RGX_CR_PM_GFL1_LOAD, 1U, FW_POLL_PULSE);
	}

	rgx_cr_write64(RGX_CR_PM_MTILE_ARRAY,
		       pm->mtile_array_addr ? pm->mtile_array_addr :
					      0x0000008000000000ULL);
	rgx_cr_write64(RGX_CR_PM_VHEAP_TABLE, pm->vheap_table_addr);
	rgx_cr_write64(RGX_CR_PM_MLIST1_BASE, pm->mlist_addr);
	rgx_cr_write32(RGX_CR_PM_CONTEXT_PB_BASE, pm->shared_pb ? 0U : 3U);
	rgx_cr_write32(RGX_CR_PM_CTX_LOAD_FLAGS0, 0x00010100U);
	rgx_cr_write32(RGX_CR_PM_CTX_LOAD_FLAGS1, 0x00000101U);

	rgx_cr_write64(RGX_CR_PM_ALIST_SP_LOAD_VAL, pm->alist_sp);
	rgx_cr_write32(RGX_CR_PM_ALIST_SP_LOAD, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PM_ALIST_SP_LOAD, 1U, FW_POLL_PULSE);

	rgx_cr_write64(RGX_CR_PM_MLIST_SP_LOAD_VAL, pm->mlist_sp);
	rgx_cr_write32(RGX_CR_PM_MLIST_SP_LOAD, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_PM_MLIST_SP_LOAD, 1U, FW_POLL_PULSE);

	rgx_cr_write64(RGX_CR_BIF_PM_CAT_BASE_VCE1, pm->pm_cat_base_vce);
	rgx_cr_write64(RGX_CR_BIF_PM_CAT_BASE_TE1, pm->pm_cat_base_te);
	rgx_cr_write64(RGX_CR_BIF_PM_CAT_BASE_ALIST1, pm->pm_cat_base_alist);
	rgx_cr_write32(RGX_CR_BIF_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	rgx_cr_write32(RGX_CR_BIFPM_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	(void)fw_poll_cr32_clear(RGX_CR_BIF_MMU_STATUS,
				 RGX_CR_BIF_MMU_STATUS_BUSY_EN,
				 FW_POLL_SHORT);
	meta_mb();
	fw_pm_handshakes();
}

static void fw_pm_save_ctx1(volatile struct open_rogue_pm_state *out)
{
	out->local_fl_sp = rgx_cr_read32(RGX_CR_PM_LFL1_SP_LIVE);
	out->local_fl_pb_pages = rgx_cr_read32(RGX_CR_PM_LFL1_PB_LIVE);
	out->local_fl_mmu_pages = rgx_cr_read32(RGX_CR_PM_LFL1_MMU_LIVE);
	out->global_fl_sp = rgx_cr_read32(RGX_CR_PM_GFL1_SP_LIVE);
	out->global_fl_pb_pages = rgx_cr_read32(RGX_CR_PM_GFL1_PB_LIVE);
	out->global_fl_mmu_pages = rgx_cr_read32(RGX_CR_PM_GFL1_MMU_LIVE);
	out->alist_sp = rgx_cr_read64(RGX_CR_PM_ALIST1_SP_LIVE);
	out->mlist_sp = rgx_cr_read64(RGX_CR_PM_MLIST1_SP_LIVE);
	out->pm_cat_base_vce = rgx_cr_read64(RGX_CR_BIF_PM_CAT_BASE_VCE1);
	out->pm_cat_base_te = rgx_cr_read64(RGX_CR_BIF_PM_CAT_BASE_TE1);
	out->pm_cat_base_alist = rgx_cr_read64(RGX_CR_BIF_PM_CAT_BASE_ALIST1);
}

fw_u32 fw_geom_exec(volatile struct open_rogue_fw_shared *sh)
{
	volatile struct open_rogue_job_page *jp =
		(volatile struct open_rogue_job_page *)OPEN_ROGUE_META_JOB_ADDR;
	fw_u32 sts;

	fw_bind_bif_dm(RGX_CR_BIF_CAT_BASE_INDEX_TA_SHIFT, jp->u.geom.pc_phys);

	rgx_cr_write32(RGX_CR_EVENT_CLEAR,
		       RGX_CR_EVENT_STATUS_TA_FINISHED |
		       RGX_CR_EVENT_STATUS_TA_TERMINATE |
		       RGX_CR_EVENT_STATUS_PM_OUT_OF_MEM |
		       RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT);

	if (jp->u.geom.first_kick)
		fw_pm_load_ctx0(&jp->u.geom.pm);
	else
		fw_pm_handshakes();

	/* VDM & TA context/RTC registers */
	rgx_cr_write64(RGX_CR_VDM_CTRL_STREAM_BASE, jp->u.geom.vdm_ctrl_stream_base);
	rgx_cr_write64(RGX_CR_VDM_CALL_STACK_POINTER, jp->u.geom.vdm_call_stack_pointer);
	rgx_cr_write64(RGX_CR_VDM_CONTEXT_STATE_BASE, jp->u.geom.vdm_context_state_base);
	rgx_cr_write64(RGX_CR_TA_RTC_ADDR, jp->u.geom.ta_rtc_addr);
	rgx_cr_write64(RGX_CR_TA_CONTEXT_STATE_BASE, jp->u.geom.ta_context_state_base);
	rgx_cr_write64(RGX_CR_TPU_BORDER_COLOUR_TABLE_3D,
		       jp->u.geom.tpu_border_colour_table);

	/* TE & PPP registers (preserve Series 6 hardware reset defaults on 0x0C30/0x0CA0) */
	rgx_cr_write32(RGX_CR_TE_AA, jp->u.geom.te_aa);
	rgx_cr_write32(RGX_CR_TE_MTILE1, jp->u.geom.te_mtile1);
	rgx_cr_write32(RGX_CR_TE_MTILE2, jp->u.geom.te_mtile2);
	rgx_cr_write32(RGX_CR_TE_SCREEN, jp->u.geom.te_screen);
	rgx_cr_write32(RGX_CR_TE_MTILE_STRIDE, jp->u.geom.mtile_stride);
	rgx_cr_write32(RGX_CR_TE_PSG, jp->u.geom.te_psg);
	rgx_cr_write64(RGX_CR_TE_PSGREGION_ADDR, jp->u.geom.te_psgregion_addr);
	rgx_cr_write64(RGX_CR_TE_TPC_ADDR, jp->u.geom.te_tpc_addr);
	rgx_cr_write32(RGX_CR_PPP_GRIDOFFSET, 0U);
	rgx_cr_write64(RGX_CR_PPP_MULTISAMPLECTL, jp->u.geom.ppp_multisamplectl);
	rgx_cr_write32(RGX_CR_PPP_CTRL, jp->u.geom.ppp_ctrl);
	rgx_cr_write64(RGX_CR_PPP_WCLAMP, 0x3089705F3089705FULL);
	rgx_cr_write32(RGX_CR_PPP_SCREEN, jp->u.geom.ppp_screen);
	rgx_cr_write32(0x0CE0U, jp->u.geom.first_kick ? 1U : 3U);
	meta_mb();

	/* Context acceptance handshake before triggering VDM */
	rgx_cr_write32(RGX_CR_TA_CTX_ACCEPT, 1U);
	(void)fw_poll_cr32_clear(RGX_CR_TA_CTX_ACCEPT, 1U, FW_POLL_PULSE);
	meta_mb();

	/* Launch TA/VDM */
	rgx_cr_write32(RGX_CR_VDM_START, 1U);

	sts = fw_wait_event(sh, jp,
			    RGX_CR_EVENT_STATUS_TA_FINISHED |
			    RGX_CR_EVENT_STATUS_PM_OUT_OF_MEM);
	if (sts == OPEN_ROGUE_STS_OK) {
		fw_u32 ev = jp->last_event_status;

		fw_pm_save_ctx0(&jp->pm_out);
		if (ev & RGX_CR_EVENT_STATUS_PM_OUT_OF_MEM) {
			rgx_cr_write32(RGX_CR_PM_PAGE_MANAGEOP, 1U);
			(void)fw_poll_cr32_set(RGX_CR_PM_PAGE_MANAGEOP_STATUS,
					       1U, FW_POLL_SHORT);
			rgx_cr_write32(RGX_CR_EVENT_CLEAR,
				       RGX_CR_EVENT_STATUS_PM_OUT_OF_MEM);
			fw_slc_flush_inval();
			return OPEN_ROGUE_STS_PM_OOM;
		}
		rgx_cr_write32(0x0C50U, 0x40000000U);
		(void)fw_poll_cr32_clear(0x0C50U, 0x40000000U, FW_POLL_PULSE);
		rgx_cr_write32(RGX_CR_EVENT_CLEAR, RGX_CR_EVENT_STATUS_TA_FINISHED);
		jp->jobs_done_geom = jp->jobs_done_geom + 1U;
	}
	fw_dm_finish_clocks_and_cache();
	return sts;
}

fw_u32 fw_geom_resume(volatile struct open_rogue_fw_shared *sh)
{
	volatile struct open_rogue_job_page *jp =
		(volatile struct open_rogue_job_page *)OPEN_ROGUE_META_JOB_ADDR;
	fw_u32 sts;

	rgx_cr_write64(RGX_CR_CLK_CTRL, RGX_CR_CLK_CTRL_ALL_ON);
	(void)rgx_cr_read32(RGX_CR_CLK_STATUS);
	fw_slc_flush_inval();

	/* Reload PM ctx 0 with updated freelist / post-PR zero ALIST/MLIST SPs */
	fw_pm_load_ctx0(&jp->u.geom.pm);
	rgx_cr_write32(RGX_CR_PM_PAGE_MANAGEOP, 0U);
	meta_mb();

	sts = fw_wait_event(sh, jp,
			    RGX_CR_EVENT_STATUS_TA_FINISHED |
			    RGX_CR_EVENT_STATUS_PM_OUT_OF_MEM);
	if (sts == OPEN_ROGUE_STS_OK) {
		fw_u32 ev = jp->last_event_status;

		fw_pm_save_ctx0(&jp->pm_out);
		if (ev & RGX_CR_EVENT_STATUS_PM_OUT_OF_MEM) {
			rgx_cr_write32(RGX_CR_PM_PAGE_MANAGEOP, 1U);
			(void)fw_poll_cr32_set(RGX_CR_PM_PAGE_MANAGEOP_STATUS,
					       1U, FW_POLL_SHORT);
			rgx_cr_write32(RGX_CR_EVENT_CLEAR,
				       RGX_CR_EVENT_STATUS_PM_OUT_OF_MEM);
			fw_slc_flush_inval();
			return OPEN_ROGUE_STS_PM_OOM;
		}
		rgx_cr_write32(0x0C50U, 0x40000000U);
		(void)fw_poll_cr32_clear(0x0C50U, 0x40000000U, FW_POLL_PULSE);
		rgx_cr_write32(RGX_CR_EVENT_CLEAR, RGX_CR_EVENT_STATUS_TA_FINISHED);
		jp->jobs_done_geom = jp->jobs_done_geom + 1U;
	}
	fw_dm_finish_clocks_and_cache();
	return sts;
}

fw_u32 fw_frag_exec(volatile struct open_rogue_fw_shared *sh)
{
	volatile struct open_rogue_job_page *jp =
		(volatile struct open_rogue_job_page *)OPEN_ROGUE_META_JOB_ADDR;
	fw_u32 n, sts;

	fw_bind_bif_dm(RGX_CR_BIF_CAT_BASE_INDEX_PIXEL_SHIFT, jp->u.frag.pc_phys);

	rgx_cr_write32(RGX_CR_EVENT_CLEAR,
		       RGX_CR_EVENT_STATUS_PIXELBE_END |
		       RGX_CR_EVENT_STATUS_PM_3D_MEM_FREE |
		       RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT);

	/* Load HWRTData / TA-allocated PM state into PM ctx 1 */
	fw_pm_load_ctx1(&jp->u.frag.pm);
	rgx_cr_write32(RGX_CR_PM_PARTIAL_RENDER_ENABLE,
		       jp->u.frag.is_partial_render ? 1U : 0U);
	rgx_cr_write32(RGX_CR_PM_3D_MEM_FREE_ENABLE, 1U);

	/* USC clear/output registers */
	rgx_cr_write32(RGX_CR_USC_PIXEL_OUTPUT_CTRL, jp->u.frag.usc_pixel_output_ctrl);
	for (n = 0; n < 4U; n++)
		rgx_cr_write32(RGX_CR_USC_CLEAR_REGISTER(n),
			       jp->u.frag.usc_clear_register[n]);
	rgx_cr_write32(RGX_CR_USC_VIEW_IDX, jp->u.frag.view_idx & 0xFFU);

	/* ISP geometry/tile/bg/scissor/ZLS registers */
	rgx_cr_write64(RGX_CR_ISP_MTILE_BASE, jp->u.frag.isp_mtile_base);
	rgx_cr_write32(RGX_CR_ISP_MTILE_SIZE, jp->u.frag.isp_mtile_size);
	rgx_cr_write32(RGX_CR_ISP_RGN, jp->u.frag.isp_rgn_stride);
	rgx_cr_write32(RGX_CR_ISP_AA, jp->u.frag.isp_aa);
	rgx_cr_write32(RGX_CR_ISP_CTL, jp->u.frag.isp_ctl);
	rgx_cr_write32(RGX_CR_ISP_BGOBJDEPTH, jp->u.frag.isp_bgobjdepth);
	rgx_cr_write32(RGX_CR_ISP_BGOBJVALS, jp->u.frag.isp_bgobjvals);
	rgx_cr_write32(RGX_CR_ISP_GRIDOFFSET, 0U);
	rgx_cr_write64(RGX_CR_ISP_MULTISAMPLECTL, jp->u.frag.multi_sample_ctl);
	rgx_cr_write64(RGX_CR_ISP_SCISSOR_BASE, jp->u.frag.isp_scissor_base);
	rgx_cr_write64(RGX_CR_ISP_DBIAS_BASE, jp->u.frag.isp_dbias_base);
	rgx_cr_write64(RGX_CR_ISP_OCLQRY_BASE, jp->u.frag.isp_oclqry_base);

	if (!jp->u.frag.is_partial_render && jp->u.frag.isp_zlsctl != 0ULL) {
		rgx_cr_write64(RGX_CR_ISP_ZLSCTL, jp->u.frag.isp_zlsctl);
		rgx_cr_write64(RGX_CR_ISP_ZLOAD_BASE, jp->u.frag.isp_zload_store_base);
		rgx_cr_write64(RGX_CR_ISP_ZSTORE_BASE, jp->u.frag.isp_zload_store_base);
		rgx_cr_write64(RGX_CR_ISP_STENCIL_LOAD_BASE,
			       jp->u.frag.isp_stencil_load_store_base);
		rgx_cr_write64(RGX_CR_ISP_STENCIL_STORE_BASE,
			       jp->u.frag.isp_stencil_load_store_base);
	} else {
		rgx_cr_write64(RGX_CR_ISP_ZLSCTL, 0ULL);
		rgx_cr_write64(RGX_CR_ISP_ZLOAD_BASE, 0ULL);
		rgx_cr_write64(RGX_CR_ISP_ZSTORE_BASE, 0ULL);
		rgx_cr_write64(RGX_CR_ISP_STENCIL_LOAD_BASE, 0ULL);
		rgx_cr_write64(RGX_CR_ISP_STENCIL_STORE_BASE, 0ULL);
	}

	rgx_cr_write64(RGX_CR_TPU_BORDER_COLOUR_TABLE_3D,
		       jp->u.frag.tpu_border_colour_table);

	/* Background object PDS program */
	rgx_cr_write64(RGX_CR_PDS_BGRND0_BASE, jp->u.frag.pds_bgnd[0]);
	rgx_cr_write64(RGX_CR_PDS_BGRND1_BASE, jp->u.frag.pds_bgnd[1]);
	rgx_cr_write64(0x06B0U, 0ULL);
	rgx_cr_write64(RGX_CR_PDS_BGRND3_SIZEINFO, jp->u.frag.pds_bgnd[2]);

	/* End-of-tile pixel-event PDS program */
	rgx_cr_write32(RGX_CR_EVENT_PIXEL_PDS_CODE,
		       jp->u.frag.event_pixel_pds_code ?
		       jp->u.frag.event_pixel_pds_code : 0x80U);
	rgx_cr_write32(RGX_CR_EVENT_PIXEL_PDS_DATA, jp->u.frag.event_pixel_pds_data);
	rgx_cr_write32(RGX_CR_EVENT_PIXEL_PDS_INFO, jp->u.frag.event_pixel_pds_info);

	/* PBE MRT output words */
	for (n = 0; n < 8U; n++) {
		rgx_cr_write64(RGX_CR_PBE_WORD0_MRT(n), jp->u.frag.pbe_word[n][0]);
		rgx_cr_write64(RGX_CR_PBE_WORD1_MRT(n), jp->u.frag.pbe_word[n][1]);
	}

	/* Pipe reset before normal 3D launch */
	rgx_cr_write32(RGX_CR_ISP_RENDER, 0U);
	rgx_cr_write32(RGX_CR_ISP_RENDER_ORIGIN, 0U);
	rgx_cr_write64(RGX_CR_ISP_FAST2D_CFG, 0ULL);
	rgx_cr_write32(RGX_CR_PM_3D_START_CTL, 0U);
	rgx_cr_write32(RGX_CR_PM_3D_DEALLOC_RESET, 0U);
	meta_mb();

	/* Trigger 3D pixel pipe */
	rgx_cr_write32(RGX_CR_ISP_START_RENDER, 1U);

	sts = fw_wait_event(sh, jp, RGX_CR_EVENT_STATUS_PIXELBE_END);
	if (sts == OPEN_ROGUE_STS_OK) {
		/*
		 * Wait for both Series 6 G6430 ISP pipes to assert EOR (0x3 in
		 * RGX_CR_ISP_STATUS) and PM 3D memory deallocation to complete.
		 */
		(void)fw_poll_cr32_set(RGX_CR_ISP_STATUS, 0x1U, FW_POLL_PULSE);
		(void)fw_poll_cr32_clear(RGX_CR_ISP_STATUS, 0x2U, FW_POLL_PULSE);
		(void)fw_poll_cr32_set(RGX_CR_EVENT_STATUS,
				       RGX_CR_EVENT_STATUS_PM_3D_MEM_FREE,
				       FW_POLL_SHORT);
		/* Clear PM_3D_MEM_FREE before PIXELBE_END_RENDER */
		rgx_cr_write32(RGX_CR_EVENT_CLEAR, RGX_CR_EVENT_STATUS_PM_3D_MEM_FREE);
		rgx_cr_write32(RGX_CR_EVENT_CLEAR, RGX_CR_EVENT_STATUS_PIXELBE_END);
		rgx_cr_write32(RGX_CR_PM_PARTIAL_RENDER_ENABLE, 0U);
		fw_pm_save_ctx1(&jp->pm_out);
		jp->jobs_done_frag = jp->jobs_done_frag + 1U;
	}
	fw_dm_finish_clocks_and_cache();
	return sts;
}
