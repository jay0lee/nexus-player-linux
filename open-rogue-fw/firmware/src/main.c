/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * main.c - Clean-room bare-metal META2 firmware runtime for PowerVR Rogue GPUs.
 */

#include "rogue_cr.h"
#include "open_rogue_fwif.h"
#include "meta_io.h"

#ifndef BVNC_STR
#define BVNC_STR "unknown"
#endif

fw_u32 fw_tla_exec(volatile struct open_rogue_fw_shared *sh,
		   const struct open_rogue_cmd *cmd);
fw_u32 fw_init_3d(volatile struct open_rogue_fw_shared *sh);
void fw_deinit_3d(void);
fw_u32 fw_cdm_exec(volatile struct open_rogue_fw_shared *sh);
fw_u32 fw_tq3d_exec(volatile struct open_rogue_fw_shared *sh);
fw_u32 fw_geom_exec(volatile struct open_rogue_fw_shared *sh);
fw_u32 fw_geom_resume(volatile struct open_rogue_fw_shared *sh);
fw_u32 fw_frag_exec(volatile struct open_rogue_fw_shared *sh);

static void fw_putc(volatile struct open_rogue_fw_shared *sh, char c)
{
	fw_u32 pos = sh->trace_write_pos;

	sh->trace_buf[pos & (OPEN_ROGUE_TRACE_BUF_SIZE - 1U)] = c;
	sh->trace_write_pos = pos + 1U;
}

void fw_puts(volatile struct open_rogue_fw_shared *sh, const char *s)
{
	while (*s)
		fw_putc(sh, *s++);
}

void fw_puthex32(volatile struct open_rogue_fw_shared *sh, fw_u32 val)
{
	static const char hex[] = "0123456789abcdef";
	int shift;

	for (shift = 28; shift >= 0; shift -= 4)
		fw_putc(sh, hex[(val >> shift) & 0xFU]);
}

void fw_puthex64(volatile struct open_rogue_fw_shared *sh, fw_u64 val)
{
	fw_puthex32(sh, (fw_u32)(val >> 32));
	fw_putc(sh, '_');
	fw_puthex32(sh, (fw_u32)(val & 0xFFFFFFFFU));
}

void fw_slc_flush_inval(void)
{
	int i;

	meta_mb();
	rgx_cr_write32(RGX_CR_SLC_CTRL_FLUSH_INVAL, RGX_CR_SLC_CTRL_FLUSH_INVAL_ALL);
	for (i = 0; i < 100000; i++) {
		if ((rgx_cr_read32(RGX_CR_SLC_STATUS0) & RGX_CR_SLC_STATUS0_PENDING_MASK) == 0U)
			break;
	}
	meta_mb();
}

void fw_mmu_and_slc_flush(void)
{
	int i;

	rgx_cr_write32(RGX_CR_BIF_CTRL_INVAL, RGX_CR_BIF_CTRL_INVAL_ALL);
	for (i = 0; i < 100000; i++) {
		if ((rgx_cr_read32(RGX_CR_BIF_MMU_STATUS) & RGX_CR_BIF_MMU_STATUS_BUSY_EN) == 0U)
			break;
	}

	fw_slc_flush_inval();
}

static void fw_capture_bif_telemetry(volatile struct open_rogue_fw_shared *sh)
{
	fw_u64 b0_mmu = rgx_cr_read64(RGX_CR_BIF_FAULT_BANK0_MMU_STATUS);
	fw_u64 b0_req = rgx_cr_read64(RGX_CR_BIF_FAULT_BANK0_REQ_STATUS);
	fw_u64 b1_mmu = rgx_cr_read64(RGX_CR_BIF_FAULT_BANK1_MMU_STATUS);
	fw_u64 b1_req = rgx_cr_read64(RGX_CR_BIF_FAULT_BANK1_REQ_STATUS);

	sh->last_bif_mmu_status = b0_mmu ? b0_mmu : b1_mmu;
	sh->last_bif_req_status = b0_mmu ? b0_req : b1_req;
	sh->last_tla_status = rgx_cr_read64(RGX_CR_TLA_STATUS);
}

void fw_main(fw_u32 boot_arg)
{
	volatile struct open_rogue_fw_shared *sh =
		(volatile struct open_rogue_fw_shared *)OPEN_ROGUE_META_SHARED_ADDR;
	fw_u64 core_id, core_rev;
	fw_u32 meta_id;

	(void)boot_arg;

	sh->fw_state = OPEN_ROGUE_FW_STATE_BOOTING;
	meta_mb();

	core_id = rgx_cr_read64(RGX_CR_CORE_ID);
	core_rev = rgx_cr_read64(RGX_CR_CORE_REVISION);
	meta_id = meta_read32(META_CR_CORE_ID);

	sh->hw_core_id_lo = (fw_u32)(core_id & 0xFFFFFFFFU);
	sh->hw_core_id_hi = (fw_u32)(core_id >> 32);
	sh->hw_core_rev_lo = (fw_u32)(core_rev & 0xFFFFFFFFU);
	sh->hw_meta_core_id = meta_id;
	sh->abi_version = OPEN_ROGUE_ABI_VERSION;
	sh->magic = OPEN_ROGUE_FW_MAGIC;

	fw_puts(sh, "[open-rogue-fw] Booted META2 firmware (profile BVNC ");
	fw_puts(sh, BVNC_STR);
	fw_puts(sh, ")\n[open-rogue-fw] RGX_CORE_ID=0x");
	fw_puthex64(sh, core_id);
	fw_puts(sh, " CORE_REV=0x");
	fw_puthex32(sh, (fw_u32)core_rev);
	fw_puts(sh, " META_ID=0x");
	fw_puthex32(sh, meta_id);
	fw_putc(sh, '\n');

	fw_capture_bif_telemetry(sh);
	sh->irq_raised_count = sh->irq_raised_count + 1U;
	meta_raise_host_irq();
	meta_mb();
	sh->fw_state = OPEN_ROGUE_FW_STATE_READY;
	meta_mb();

	/* Main firmware command processing loop */
	for (;;) {
		fw_u32 ridx, widx;

		sh->heartbeat = sh->heartbeat + 1U;
		ridx = sh->kccb_read_idx;
		widx = sh->kccb_write_idx;

		if (ridx == widx)
			continue;

		while (ridx != widx) {
			fw_u32 slot = ridx & OPEN_ROGUE_KCCB_MASK;
			struct open_rogue_cmd cmd;
			fw_u32 status = OPEN_ROGUE_STS_OK;

			/* Ensure uncached host KCCB/job_page writes are visible past SLC */
			fw_slc_flush_inval();

			cmd.opcode = sh->kccb[slot].opcode;
			cmd.seq = sh->kccb[slot].seq;
			cmd.dev_vaddr = sh->kccb[slot].dev_vaddr;
			cmd.arg0 = sh->kccb[slot].arg0;
			cmd.arg1 = sh->kccb[slot].arg1;

			sh->fw_state = OPEN_ROGUE_FW_STATE_BUSY;
			meta_mb();

			switch (cmd.opcode) {
			case OPEN_ROGUE_CMD_NOP_PING:
				sh->last_result_lo = cmd.arg0 ^ 0xA5A50000U;
				sh->last_result_hi = ~cmd.arg1;
				fw_puts(sh, "[open-rogue-fw] CMD_NOP_PING seq=0x");
				fw_puthex32(sh, cmd.seq);
				fw_puts(sh, " reply=0x");
				fw_puthex32(sh, sh->last_result_lo);
				fw_putc(sh, '\n');
				break;

			case OPEN_ROGUE_CMD_MMU_FLUSH:
				fw_mmu_and_slc_flush();
				sh->last_result_lo = 1U;
				sh->last_result_hi = 0U;
				fw_puts(sh, "[open-rogue-fw] CMD_MMU_FLUSH ok\n");
				break;

			case OPEN_ROGUE_CMD_READ_RGX64: {
				fw_u64 v = rgx_cr_read64(cmd.arg0 & 0xFFFFU);

				sh->last_result_lo = (fw_u32)(v & 0xFFFFFFFFU);
				sh->last_result_hi = (fw_u32)(v >> 32);
				fw_puts(sh, "[open-rogue-fw] CMD_READ_RGX64 [0x");
				fw_puthex32(sh, cmd.arg0 & 0xFFFFU);
				fw_puts(sh, "]=0x");
				fw_puthex64(sh, v);
				fw_putc(sh, '\n');
				break;
			}

			case OPEN_ROGUE_CMD_TLA_EXEC:
				status = fw_tla_exec(sh, &cmd);
				break;

			case OPEN_ROGUE_CMD_WRITE_RGX: {
				fw_u32 off = cmd.arg0 & 0xFFFFU;

				if (cmd.arg1 == 1U)
					rgx_cr_write32(off, (fw_u32)cmd.dev_vaddr);
				else
					rgx_cr_write64(off, cmd.dev_vaddr);
				meta_mb();
				sh->last_result_lo = 1U;
				sh->last_result_hi = 0U;
				break;
			}

			case OPEN_ROGUE_CMD_INIT_3D:
				status = fw_init_3d(sh);
				break;

			case OPEN_ROGUE_CMD_CDM_EXEC:
				status = fw_cdm_exec(sh);
				break;

			case OPEN_ROGUE_CMD_TQ3D_EXEC:
				status = fw_tq3d_exec(sh);
				break;

			case OPEN_ROGUE_CMD_GEOM_EXEC:
				status = fw_geom_exec(sh);
				break;

			case OPEN_ROGUE_CMD_FRAG_EXEC:
				status = fw_frag_exec(sh);
				break;

			case OPEN_ROGUE_CMD_GEOM_RESUME:
				status = fw_geom_resume(sh);
				break;

			case OPEN_ROGUE_CMD_HALT:
				fw_deinit_3d();
				fw_puts(sh, "[open-rogue-fw] CMD_HALT shutting down Thread 0\n");
				ridx = ridx + 1U;
				sh->kccb_read_idx = ridx;
				sh->last_cmd_status = OPEN_ROGUE_STS_OK;
				sh->fw_state = OPEN_ROGUE_FW_STATE_HALTED;
				sh->irq_raised_count = sh->irq_raised_count + 1U;
				meta_raise_host_irq();
				meta_mb();
				sh->last_completed_seq = cmd.seq;
				meta_mb();
				return;

			default:
				status = OPEN_ROGUE_STS_ERR_BAD_CMD;
				fw_puts(sh, "[open-rogue-fw] Unknown opcode 0x");
				fw_puthex32(sh, cmd.opcode);
				fw_putc(sh, '\n');
				break;
			}

			fw_capture_bif_telemetry(sh);
			ridx = ridx + 1U;
			sh->last_cmd_status = status;
			sh->kccb_read_idx = ridx;
			sh->fw_state = OPEN_ROGUE_FW_STATE_READY;
			sh->irq_raised_count = sh->irq_raised_count + 1U;
			fw_slc_flush_inval();
			meta_raise_host_irq();
			meta_mb();
			sh->last_completed_seq = cmd.seq;
			fw_slc_flush_inval();

			widx = sh->kccb_write_idx;
		}
	}
}
