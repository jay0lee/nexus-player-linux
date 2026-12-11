/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * tla_2d.c - PowerVR Rogue 2D TLA hardware blitter submission from META2.
 */

#include "rogue_cr.h"
#include "open_rogue_fwif.h"
#include "meta_io.h"

void fw_puts(volatile struct open_rogue_fw_shared *sh, const char *s);
void fw_puthex32(volatile struct open_rogue_fw_shared *sh, fw_u32 val);
void fw_puthex64(volatile struct open_rogue_fw_shared *sh, fw_u64 val);
void fw_mmu_and_slc_flush(void);

fw_u32 fw_tla_exec(volatile struct open_rogue_fw_shared *sh,
		   const struct open_rogue_cmd *cmd)
{
	fw_u64 clk_ctrl, kick_val;
	fw_u32 ev = 0U;
	int i;

	if ((RGX_HAS_TLA) == 0) {
		fw_puts(sh, "[open-rogue-fw] TLA not present on this BVNC\n");
		return OPEN_ROGUE_STS_ERR_BAD_CMD;
	}

	/* Ensure all RGX & TLA clocks are ON during 2D execution and BIF/SLC are clean */
	clk_ctrl = rgx_cr_read64(RGX_CR_CLK_CTRL);
	clk_ctrl = (clk_ctrl & RGX_CR_CLK_CTRL_TLA_CLRMSK) | RGX_CR_CLK_CTRL_TLA_ON;
	rgx_cr_write64(RGX_CR_CLK_CTRL, clk_ctrl);
	meta_mb();

	/* Select Page Catalogue 0 for TLA (shift 24 = 0) and flush TLB + SLC */
	rgx_cr_write64(RGX_CR_BIF_CAT_BASE_INDEX, 0ULL);
	fw_mmu_and_slc_flush();

	/* Clear prior TLA_COMPLETE / MMU_PAGE_FAULT events */
	rgx_cr_write32(RGX_CR_EVENT_CLEAR,
		       RGX_CR_EVENT_STATUS_TLA_COMPLETE | RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT);
	meta_mb();

	/* Pulse TLA soft-reset, write 64-bit RGX_CR_TLA_CMD_STREAM (0x0188):
	 * [49:40]=burst_qwords, [39:0]=dev_vaddr, and pulse 32-bit
	 * RGX_CR_TLA_START_CMD_STREAM (0x0180).
	 */
	kick_val = (((fw_u64)(cmd->arg0 & 0x3FFU)) << 40) |
		   (cmd->dev_vaddr & 0x000000FFFFFFFFFFULL);

	if ((cmd->arg1 & OPEN_ROGUE_TLA_FLAG_QUIET) == 0U) {
		fw_puts(sh, "[open-rogue-fw] Kick TLA CMD_STREAM=0x");
		fw_puthex64(sh, kick_val);
		fw_puts(sh, "\n");
	}

	rgx_cr_write64(RGX_CR_SOFT_RESET, RGX_CR_SOFT_RESET_TLA_EN);
	(void)rgx_cr_read32(RGX_CR_SOFT_RESET);
	rgx_cr_write64(RGX_CR_SOFT_RESET, 0ULL);
	(void)rgx_cr_read64(RGX_CR_SOFT_RESET);

	rgx_cr_write32(RGX_CR_EVENT_CLEAR,
		       RGX_CR_EVENT_STATUS_TLA_COMPLETE | RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT);
	meta_mb();

	rgx_cr_write64(RGX_CR_TLA_CMD_STREAM, kick_val);
	meta_mb();
	rgx_cr_write32(RGX_CR_TLA_START_CMD_STREAM, RGX_CR_TLA_START_CMD_STREAM_PULSE);
	meta_mb();

	/* Poll for TLA_COMPLETE or BIF MMU fault (sized for large 1080p multi-blit batches) */
	for (i = 0; i < 20000000; i++) {
		ev = rgx_cr_read32(RGX_CR_EVENT_STATUS);
		if (ev & RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT) {
			fw_puts(sh, "[open-rogue-fw] TLA BIF page fault! EV=0x");
			fw_puthex32(sh, ev);
			fw_puts(sh, " B0_REQ=0x");
			fw_puthex64(sh, rgx_cr_read64(RGX_CR_BIF_FAULT_BANK0_REQ_STATUS));
			fw_puts(sh, " B1_MMU=0x");
			fw_puthex64(sh, rgx_cr_read64(RGX_CR_BIF_FAULT_BANK1_MMU_STATUS));
			fw_puts(sh, " B1_REQ=0x");
			fw_puthex64(sh, rgx_cr_read64(RGX_CR_BIF_FAULT_BANK1_REQ_STATUS));
			fw_puts(sh, "\n");
			return OPEN_ROGUE_STS_ERR_BIF_FAULT;
		}
		if (ev & RGX_CR_EVENT_STATUS_TLA_COMPLETE)
			break;
	}

	if (!(ev & RGX_CR_EVENT_STATUS_TLA_COMPLETE)) {
		fw_puts(sh, "[open-rogue-fw] TLA timeout! TLA_STATUS=0x");
		fw_puthex64(sh, rgx_cr_read64(RGX_CR_TLA_STATUS));
		fw_puts(sh, "\n");
		return OPEN_ROGUE_STS_ERR_TIMEOUT;
	}

	/* Wait for TLA_STATUS_BUSY to clear and flush SLC */
	for (i = 0; i < 1000000; i++) {
		if ((rgx_cr_read64(RGX_CR_TLA_STATUS) & RGX_CR_TLA_STATUS_BUSY_EN) == 0ULL)
			break;
	}
	rgx_cr_write32(RGX_CR_EVENT_CLEAR, RGX_CR_EVENT_STATUS_TLA_COMPLETE);
	fw_mmu_and_slc_flush();

	sh->tla_kicks_done = sh->tla_kicks_done + 1U;
	sh->last_tla_status = rgx_cr_read64(RGX_CR_TLA_STATUS);
	sh->last_result_lo = sh->tla_kicks_done;
	sh->last_result_hi = (fw_u32)(sh->last_tla_status >> 39); /* BLIT_COUNT */

	if ((cmd->arg1 & OPEN_ROGUE_TLA_FLAG_QUIET) == 0U) {
		fw_puts(sh, "[open-rogue-fw] TLA complete! kicks=0x");
		fw_puthex32(sh, sh->tla_kicks_done);
		fw_puts(sh, " blit_cnt=0x");
		fw_puthex32(sh, sh->last_result_hi);
		fw_puts(sh, "\n");
	}

	return OPEN_ROGUE_STS_OK;
}
