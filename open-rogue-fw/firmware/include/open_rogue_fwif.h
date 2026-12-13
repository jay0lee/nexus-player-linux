/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * open_rogue_fwif.h - Clean-room Host <-> PowerVR Rogue META2 Firmware ABI.
 *
 * All fields use explicit 32/64-bit little-endian types so the layout is
 * identical between 32-bit metag-elf-gcc and 64-bit/32-bit Linux hosts.
 */
#ifndef OPEN_ROGUE_FWIF_H
#define OPEN_ROGUE_FWIF_H

#ifdef __KERNEL__
#include <linux/types.h>
typedef u32 fw_u32;
typedef u64 fw_u64;
#else
typedef unsigned int fw_u32;
typedef unsigned long long fw_u64;
#endif

#define OPEN_ROGUE_FW_MAGIC          0x4F524758U /* "ORGX" */
#define OPEN_ROGUE_ABI_VERSION       2U

/* Firmware lifecycle states */
#define OPEN_ROGUE_FW_STATE_OFF      0U
#define OPEN_ROGUE_FW_STATE_BOOTING  1U
#define OPEN_ROGUE_FW_STATE_READY    2U
#define OPEN_ROGUE_FW_STATE_BUSY     3U
#define OPEN_ROGUE_FW_STATE_HALTED   4U
#define OPEN_ROGUE_FW_STATE_FAULT    0xDEAD0001U

/* KCCB command opcodes */
#define OPEN_ROGUE_CMD_NOP_PING      0x00000001U /* Echo arg0 ^ 0xA5A50000 */
#define OPEN_ROGUE_CMD_MMU_FLUSH     0x00000002U /* Invalidate BIF TLBs + flush SLC */
#define OPEN_ROGUE_CMD_READ_RGX64    0x00000003U /* Read 64-bit RGX_CR[arg0] */
#define OPEN_ROGUE_CMD_TLA_EXEC      0x00000004U /* Kick 2D TLA cmd stream @ DevVAddr */
#define OPEN_ROGUE_CMD_WRITE_RGX     0x00000005U /* Write RGX_CR[arg0]=dev_vaddr (arg1: 0=64b, 1=32b) */
#define OPEN_ROGUE_CMD_INIT_3D       0x00000006U /* Initialize 3D/Compute GPU units */
#define OPEN_ROGUE_CMD_CDM_EXEC      0x00000007U /* Execute Compute (CDM) job in job_page */
#define OPEN_ROGUE_CMD_TQ3D_EXEC     0x00000008U /* Execute 3D Transfer (TQ_3D) job in job_page */
#define OPEN_ROGUE_CMD_GEOM_EXEC     0x00000009U /* Execute Geometry (TA/VDM) job in job_page */
#define OPEN_ROGUE_CMD_FRAG_EXEC     0x0000000AU /* Execute Fragment (3D/ISP/PBE) job in job_page */
#define OPEN_ROGUE_CMD_GEOM_RESUME   0x0000000BU /* Resume paused TA after OOM/PR */
#define OPEN_ROGUE_CMD_HALT          0x000000FFU /* Cleanly stop firmware loop */

/* Flags for OPEN_ROGUE_CMD_TLA_EXEC (passed in cmd.arg1) */
#define OPEN_ROGUE_TLA_FLAG_QUIET    0x00000001U /* Omit per-kick ASCII trace strings */
#define OPEN_ROGUE_TLA_MAX_QWORDS    1023U       /* 10-bit hardware burst count limit */

/* Command status codes */
#define OPEN_ROGUE_STS_OK            0x00000000U
#define OPEN_ROGUE_STS_PM_OOM        0x00000001U /* Geometry paused on PM_OUT_OF_MEMORY */
#define OPEN_ROGUE_STS_ERR_TIMEOUT   0x80000001U
#define OPEN_ROGUE_STS_ERR_BIF_FAULT 0x80000002U
#define OPEN_ROGUE_STS_ERR_BAD_CMD   0x80000003U

#define OPEN_ROGUE_KCCB_SLOTS        16U
#define OPEN_ROGUE_KCCB_MASK         (OPEN_ROGUE_KCCB_SLOTS - 1U)
#define OPEN_ROGUE_TRACE_BUF_SIZE    2048U

/* Fixed META & GPU virtual addresses for Firmware Code, Data, and Shared ABI */
#define OPEN_ROGUE_META_CODE_ADDR    0x40000000U /* Cached SEG[2] */
#define OPEN_ROGUE_META_BOOT_UNCACHED 0xC0000000U /* Uncached SEG[6] */
#define OPEN_ROGUE_META_DATA_ADDR    0x38880000U /* Cached SEG[1] */
#define OPEN_ROGUE_META_STACK_BASE   0x3888C000U /* Grows UPWARD to 0x3888E000 */
#define OPEN_ROGUE_META_SHARED_ADDR  0xB8890000U /* Uncached SEG[5] (+0x10000 in data) */
#define OPEN_ROGUE_META_JOB_ADDR     0xB8891000U /* Uncached SEG[5] (+0x11000 in data) */
#define OPEN_ROGUE_SHARED_DATA_OFF   0x00010000U
#define OPEN_ROGUE_JOB_DATA_OFF      0x00011000U

/* 40-bit GPU Virtual Addresses in Page Catalogue 0 */
#define OPEN_ROGUE_DEVV_CODE_BASE    0xE1C0000000ULL /* 64 KiB (RGX_FIRMWARE_HEAP_BASE) */
#define OPEN_ROGUE_DEVV_DATA_BASE    0xE1C0100000ULL /* 128 KiB (shared @ +0x10000) */
#define OPEN_ROGUE_DEVV_WORK_BASE    0x8000000000ULL /* RGX_GENERAL_HEAP_BASE: TLA CSB & 2D surfaces */

struct open_rogue_cmd {
	fw_u32 opcode;
	fw_u32 seq;
	fw_u64 dev_vaddr; /* e.g., 40-bit GPU VA of TLA command stream */
	fw_u32 arg0;
	fw_u32 arg1;
	fw_u32 reserved[2];
};

struct open_rogue_fw_shared {
	/* 0x00: Firmware identification & live state */
	fw_u32 magic;
	fw_u32 abi_version;
	fw_u32 fw_state;
	fw_u32 heartbeat;

	/* 0x10: Hardware IDs read directly by META2 from silicon */
	fw_u32 hw_core_id_lo;
	fw_u32 hw_core_id_hi;
	fw_u32 hw_core_rev_lo;
	fw_u32 hw_meta_core_id;

	/* 0x20: KCCB producer/consumer indices & completion results */
	fw_u32 kccb_write_idx;     /* Written by Host */
	fw_u32 kccb_read_idx;      /* Written by Firmware */
	fw_u32 last_completed_seq; /* Written by Firmware */
	fw_u32 last_cmd_status;    /* Written by Firmware */
	fw_u32 last_result_lo;     /* Command return value (low 32) */
	fw_u32 last_result_hi;     /* Command return value (high 32) */
	fw_u32 irq_raised_count;   /* Number of host interrupts raised */
	fw_u32 tla_kicks_done;     /* Number of TLA 2D command streams completed */

	/* 0x40: BIF fault telemetry if a GPU engine faults */
	fw_u64 last_bif_mmu_status;
	fw_u64 last_bif_req_status;
	fw_u64 last_tla_status;

	/* 0x58: Trace ring write cursor */
	fw_u32 trace_write_pos;
	fw_u32 reserved_hdr;

	/* 0x60: 16-entry Kernel Command Circular Buffer (16 * 32B = 512B) */
	struct open_rogue_cmd kccb[OPEN_ROGUE_KCCB_SLOTS];

	/* 0x260: Live ASCII debug log written by META2 firmware */
	char trace_buf[OPEN_ROGUE_TRACE_BUF_SIZE];
};

/*
 * Dedicated 4 KiB uncached Host<->FW 3D/Compute job descriptor page
 * mapped at OPEN_ROGUE_META_JOB_ADDR (0xB8891000).
 */
struct open_rogue_init_3d_job {
	fw_u64 pds_exec_base;
	fw_u64 usc_exec_base;
	fw_u32 tpu_filter_flags;
	fw_u32 pad;
};

struct open_rogue_cdm_job {
	fw_u64 pc_phys; /* 40-bit Page Catalogue PA (0 = use CAT_BASE0) */
	fw_u64 cdm_ctrl_stream_base;
	fw_u64 tpu_border_colour_table;
	fw_u64 cdm_context_state_base;
	fw_u64 cdm_context_pds0;
	fw_u64 cdm_context_pds1;
	fw_u64 cdm_terminate_pds0;
	fw_u64 cdm_terminate_pds1;
};

struct open_rogue_tq3d_job {
	fw_u64 pc_phys;
	fw_u64 pds_bgnd0_base;
	fw_u64 pds_bgnd1_base;
	fw_u64 pds_bgnd3_sizeinfo;
	fw_u64 isp_mtile_base;
	fw_u64 pbe_word[3][2]; /* 3 MRTs x 2 planar PBE words */
	fw_u32 isp_rgn;
	fw_u32 isp_mtile_size;
	fw_u32 isp_render_origin;
	fw_u32 isp_ctl;
	fw_u32 isp_aa;
	fw_u32 isp_bgobjvals;
	fw_u32 isp_render;
	fw_u32 usc_pixel_output_ctrl;
	fw_u32 usc_clear_register[4];
	fw_u32 event_pixel_pds_code;
	fw_u32 event_pixel_pds_data;
	fw_u32 event_pixel_pds_info;
	fw_u32 pad;
};

struct open_rogue_pm_state {
	fw_u64 local_fl_base;
	fw_u64 global_fl_base;
	fw_u64 mtile_array_addr;
	fw_u64 vheap_table_addr;
	fw_u64 mlist_addr;
	fw_u64 alist_sp;
	fw_u64 mlist_sp;
	fw_u64 pm_cat_base_vce;
	fw_u64 pm_cat_base_te;
	fw_u64 pm_cat_base_alist;
	fw_u32 local_fl_sp;
	fw_u32 local_fl_pb_pages;
	fw_u32 local_fl_mmu_pages;
	fw_u32 global_fl_sp;
	fw_u32 global_fl_pb_pages;
	fw_u32 global_fl_mmu_pages;
	fw_u32 shared_pb;
	fw_u32 pad;
};

struct open_rogue_geom_job {
	fw_u64 pc_phys;
	fw_u64 vdm_ctrl_stream_base;
	fw_u64 vdm_call_stack_pointer;
	fw_u64 vdm_context_state_base;
	fw_u64 ta_context_state_base;
	fw_u64 ta_rtc_addr;
	fw_u64 tpu_border_colour_table;
	fw_u64 te_psgregion_addr;
	fw_u64 te_tpc_addr;
	fw_u64 ppp_multisamplectl;
	fw_u64 ppp_flipped_multisamplectl;
	fw_u32 first_kick;
	fw_u32 te_aa;
	fw_u32 te_mtile1;
	fw_u32 te_mtile2;
	fw_u32 te_screen;
	fw_u32 mtile_stride;
	fw_u32 te_psg;
	fw_u32 ppp_ctrl;
	fw_u32 ppp_screen;
	fw_u32 pad;
	struct open_rogue_pm_state pm;
};

struct open_rogue_frag_job {
	fw_u64 pc_phys;
	fw_u64 isp_mtile_base;
	fw_u64 isp_scissor_base;
	fw_u64 isp_dbias_base;
	fw_u64 isp_oclqry_base;
	fw_u64 isp_zlsctl;
	fw_u64 isp_zload_store_base;
	fw_u64 isp_stencil_load_store_base;
	fw_u64 multi_sample_ctl;
	fw_u64 flipped_multi_sample_ctl;
	fw_u64 tpu_border_colour_table;
	fw_u64 pds_bgnd[3];
	fw_u64 pbe_word[8][2];
	fw_u32 is_partial_render;
	fw_u32 isp_mtile_size;
	fw_u32 isp_rgn_stride; /* 4 * hwrtdata_common.mtile_stride */
	fw_u32 isp_aa;
	fw_u32 isp_ctl;
	fw_u32 isp_bgobjdepth;
	fw_u32 isp_bgobjvals;
	fw_u32 usc_pixel_output_ctrl;
	fw_u32 usc_clear_register[8];
	fw_u32 view_idx;
	fw_u32 event_pixel_pds_code;
	fw_u32 event_pixel_pds_data;
	fw_u32 event_pixel_pds_info;
	struct open_rogue_pm_state pm;
};

struct open_rogue_job_page {
	union {
		struct open_rogue_init_3d_job init_3d;
		struct open_rogue_cdm_job     cdm;
		struct open_rogue_tq3d_job    tq3d;
		struct open_rogue_geom_job    geom;
		struct open_rogue_frag_job    frag;
	} u;
	/* Written back by firmware after GEOM / FRAG completion */
	struct open_rogue_pm_state pm_out;
	fw_u32 last_event_status;
	fw_u32 jobs_done_cdm;
	fw_u32 jobs_done_tq3d;
	fw_u32 jobs_done_geom;
	fw_u32 jobs_done_frag;
	fw_u32 reserved[3];
};

#endif /* OPEN_ROGUE_FWIF_H */
