/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * Clean-room PowerVR Rogue hardware & META Slave Port register definitions.
 * Usable by both host kernel drivers and bare-metal META2 firmware.
 */
#ifndef OPEN_ROGUE_CR_H
#define OPEN_ROGUE_CR_H

/* Core identification & reset registers (offsets from RGX CR base) */
#define RGX_CR_CLK_CTRL                     0x0000U
#define RGX_CR_CLK_CTRL_ALL_ON              0x5555555555555555ULL
#define RGX_CR_CLK_CTRL_ALL_AUTO            0xAAAAAAAAAAAAAAAAULL
#define RGX_CR_CLK_CTRL_TLA_CLRMSK          0xFFFFFFFFFFF3FFFFULL
#define RGX_CR_CLK_CTRL_TLA_ON              0x0000000000040000ULL
#define RGX_CR_CLK_CTRL_TLA_AUTO            0x0000000000080000ULL
#define RGX_CR_CLK_STATUS                   0x0008U
#define RGX_CR_CORE_ID                      0x0018U
#define RGX_CR_CORE_REVISION                0x0020U
#define RGX_CR_DESIGNER_REV_FIELD1          0x0028U
#define RGX_CR_DESIGNER_REV_FIELD2          0x0030U
#define RGX_CR_CHANGESET_NUMBER             0x0040U

#define RGX_CR_SOFT_RESET                   0x0100U
#define RGX_CR_SOFT_RESET_MASKFULL          0x00E7FFFFFFFFFC1DULL
#define RGX_CR_SOFT_RESET_SLC_EN            0x0000000008000000ULL
#define RGX_CR_SOFT_RESET_TLA_EN            0x0000000004000000ULL
#define RGX_CR_SOFT_RESET_GARTEN_EN         0x0000000100000000ULL
#define RGX_CR_SOFT_RESET_RASCALDUSTS_EN    0x000001F8E0000000ULL
#define RGX_CR_SOFT_RESET_ALL_NO_SLC        (RGX_CR_SOFT_RESET_MASKFULL ^ RGX_CR_SOFT_RESET_SLC_EN)

#define RGX_CR_EVENT_STATUS                 0x0130U
#define RGX_CR_EVENT_STATUS_MMU_PAGE_FAULT  0x00000200U
#define RGX_CR_EVENT_STATUS_PM_3D_MEM_FREE  0x00000100U
#define RGX_CR_EVENT_STATUS_PM_OUT_OF_MEM   0x00000080U
#define RGX_CR_EVENT_STATUS_TA_TERMINATE    0x00000040U
#define RGX_CR_EVENT_STATUS_TA_FINISHED     0x00000020U
#define RGX_CR_EVENT_STATUS_PIXELBE_END     0x00000008U
#define RGX_CR_EVENT_STATUS_COMPUTE_DONE    0x00000004U
#define RGX_CR_EVENT_STATUS_TLA_COMPLETE    0x00000001U
#define RGX_CR_EVENT_CLEAR                  0x0138U

/* Parameter Manager (PM) & Freelist registers (Series 6 G6430 verified) */
#define RGX_CR_PM_MLIST_SP_LOAD             0x0190U
#define RGX_CR_PM_3D_DEALLOC_RESET          0x01C8U
#define RGX_CR_PM_LFL1_LOAD                 0x0200U
#define RGX_CR_PM_LFL0_LOAD                 0x0208U
#define RGX_CR_PM_LFL0_BASE                 0x0210U
#define RGX_CR_PM_LFL1_BASE                 0x0218U
#define RGX_CR_PM_LFL0_STACK_LO             0x0220U
#define RGX_CR_PM_LFL0_STACK_HI             0x0224U
#define RGX_CR_PM_LFL1_STACK                0x0230U
#define RGX_CR_PM_MTILE_ARRAY               0x0240U
#define RGX_CR_PM_VHEAP_TABLE               0x0248U
#define RGX_CR_PM_HANDSHAKE0                0x0250U
#define RGX_CR_PM_HANDSHAKE1                0x0258U
#define RGX_CR_PM_VHEAP_STORE               0x0260U
#define RGX_CR_PM_ALIST0_SP_LIVE            0x0270U
#define RGX_CR_PM_ALIST_SP_LOAD_VAL         0x0278U
#define RGX_CR_PM_ALIST1_SP_LIVE            0x0280U
#define RGX_CR_PM_ALIST_SP_LOAD             0x0288U
#define RGX_CR_PM_3D_START_CTL              0x0298U
#define RGX_CR_PM_PAGE_MANAGEOP             0x02A0U
#define RGX_CR_PM_PAGE_MANAGEOP_STATUS      0x02A8U
#define RGX_CR_PM_CONTEXT_PB_BASE           0x02B0U
#define RGX_CR_PM_MLIST0_SP_LIVE            0x02C0U
#define RGX_CR_PM_MLIST_SP_LOAD_VAL         0x02C8U
#define RGX_CR_PM_MLIST1_SP_LIVE            0x02D0U
#define RGX_CR_PM_MLIST0_BASE               0x02D8U
#define RGX_CR_PM_MLIST1_BASE               0x02E0U
#define RGX_CR_PM_PARTIAL_RENDER_ENABLE     0x0338U
#define RGX_CR_PM_LFL0_SP_LIVE              0x0348U
#define RGX_CR_PM_LFL1_SP_LIVE              0x0350U
#define RGX_CR_PM_UNIT_INIT_DEFAULT         0x0358U
#define RGX_CR_PM_3D_MEM_FREE_ENABLE        0x0388U
#define RGX_CR_PM_LFL0_PB_STAGE             0x0390U
#define RGX_CR_PM_LFL0_MMU_STAGE            0x0394U
#define RGX_CR_PM_LFL1_PB_STAGE             0x0398U
#define RGX_CR_PM_LFL1_MMU_STAGE            0x039CU
#define RGX_CR_PM_LFL0_PB_LIVE              0x03A0U
#define RGX_CR_PM_LFL1_PB_LIVE              0x03A8U
#define RGX_CR_PM_CTX_LOAD_FLAGS0           0x03D0U
#define RGX_CR_PM_CTX_LOAD_FLAGS1           0x03D4U
#define RGX_CR_PM_LFL0_MMU_LIVE             0x2000U
#define RGX_CR_PM_LFL1_MMU_LIVE             0x2008U
#define RGX_CR_PM_GFL1_BASE                 0x2078U
#define RGX_CR_PM_GFL1_SP_STAGE             0x2080U
#define RGX_CR_PM_GFL1_SP_LIVE              0x2088U
#define RGX_CR_PM_GFL1_PB_STAGE             0x2090U
#define RGX_CR_PM_GFL1_MMU_STAGE            0x2094U
#define RGX_CR_PM_GFL1_PB_LIVE              0x2098U
#define RGX_CR_PM_GFL1_MMU_LIVE             0x20A0U
#define RGX_CR_PM_GFL1_LOAD                 0x20A8U
#define RGX_CR_PM_GFL0_LOAD                 0x20B0U
#define RGX_CR_PM_GFL0_BASE                 0x20B8U
#define RGX_CR_PM_GFL0_SP_STAGE             0x20C0U
#define RGX_CR_PM_GFL0_SP_LIVE              0x20C8U
#define RGX_CR_PM_GFL0_PB_STAGE             0x20D0U
#define RGX_CR_PM_GFL0_MMU_STAGE            0x20D4U
#define RGX_CR_PM_GFL0_PB_LIVE              0x20D8U
#define RGX_CR_PM_GFL0_MMU_LIVE             0x20E0U

/* VDM (Geometry) & CDM (Compute) registers */
#define RGX_CR_VDM_START                    0x0400U
#define RGX_CR_VDM_CTRL_STREAM_BASE         0x0408U
#define RGX_CR_VDM_CALL_STACK_POINTER       0x0418U
#define RGX_CR_VDM_CONTEXT_STATE_BASE       0x0428U
#define RGX_CR_CDM_START                    0x0478U
#define RGX_CR_CDM_CTRL_STREAM_BASE         0x0480U
#define RGX_CR_CDM_CONTEXT_STATE_BASE       0x0498U
#define RGX_CR_CDM_CONTEXT_PDS0             0x04A8U
#define RGX_CR_CDM_CONTEXT_PDS1             0x04B0U
#define RGX_CR_CDM_TERMINATE_PDS            0x04B8U
#define RGX_CR_CDM_TERMINATE_PDS1           0x04C0U

/* PDS (Programmable Data Sequencer) registers */
#define RGX_CR_PDS_EXEC_BASE                0x0610U
#define RGX_CR_EVENT_PIXEL_PDS_CODE         0x0618U
#define RGX_CR_EVENT_PIXEL_PDS_DATA         0x0620U
#define RGX_CR_EVENT_PIXEL_PDS_INFO         0x0628U
#define RGX_CR_PDS_INIT0                    0x0660U
#define RGX_CR_PDS_INVAL_CTRL               0x0668U
#define RGX_CR_PDS_INIT1                    0x0670U
#define RGX_CR_PDS_DM_INVAL                 0x0688U
#define RGX_CR_PDS_BGRND0_BASE              0x06A0U
#define RGX_CR_PDS_BGRND1_BASE              0x06A8U
#define RGX_CR_PDS_BGRND3_SIZEINFO          0x06B8U

/* TE (Tiling Engine) & PPP (Primitive Processing Pipeline) registers */
#define RGX_CR_TE_AA                        0x0C00U
#define RGX_CR_TE_MTILE1                    0x0C08U
#define RGX_CR_TE_MTILE2                    0x0C10U
#define RGX_CR_TE_SCREEN                    0x0C18U
#define RGX_CR_TE_MTILE_STRIDE              0x0C20U
#define RGX_CR_TE_PSG                       0x0C28U
#define RGX_CR_TE_PSG_CFG0                  0x0C30U
#define RGX_CR_TE_PSG_CFG1                  0x0C34U
#define RGX_CR_TE_PSGREGION_ADDR            0x0C38U
#define RGX_CR_TE_TPC_ADDR                  0x0C40U
#define RGX_CR_TA_CTX_ACCEPT                0x0C68U
#define RGX_CR_PPP_GRIDOFFSET               0x0C78U
#define RGX_CR_PPP_MULTISAMPLECTL           0x0C80U
#define RGX_CR_PPP_CTRL                     0x0C88U
#define RGX_CR_PPP_WCLAMP                   0x0C90U
#define RGX_CR_PPP_SCREEN                   0x0C98U
#define RGX_CR_TA_RTC_ADDR                  0x0CB0U
#define RGX_CR_TA_CONTEXT_STATE_BASE        0x0CC0U
#define RGX_CR_TE_INIT_HANDSHAKE            0x0CD8U

/* ISP (Image Synthesis Processor) & ZLS registers */
#define RGX_CR_ISP_START_RENDER             0x0F00U
#define RGX_CR_ISP_RENDER                   0x0F08U
#define RGX_CR_ISP_RENDER_ORIGIN            0x0F10U
#define RGX_CR_ISP_MTILE_SIZE               0x0F18U
#define RGX_CR_ISP_MTILE_BASE               0x0F20U
#define RGX_CR_ISP_RGN                      0x0F28U
#define RGX_CR_ISP_AA                       0x0F30U
#define RGX_CR_ISP_CTL                      0x0F38U
#define RGX_CR_ISP_ZLSCTL                   0x0F48U
#define RGX_CR_ISP_ZLOAD_BASE               0x0F50U
#define RGX_CR_ISP_ZSTORE_BASE              0x0F58U
#define RGX_CR_ISP_STENCIL_LOAD_BASE        0x0F60U
#define RGX_CR_ISP_STENCIL_STORE_BASE       0x0F68U
#define RGX_CR_ISP_BGOBJDEPTH               0x0F80U
#define RGX_CR_ISP_BGOBJVALS                0x0F88U
#define RGX_CR_ISP_GRIDOFFSET               0x0FA0U
#define RGX_CR_ISP_MULTISAMPLECTL           0x0FA8U
#define RGX_CR_ISP_SCISSOR_BASE             0x0FB0U
#define RGX_CR_ISP_DBIAS_BASE               0x0FB8U
#define RGX_CR_ISP_OCLQRY_BASE              0x0FC0U
#define RGX_CR_ISP_FAST2D_CFG               0x0FC8U
#define RGX_CR_ISP_TILES_IN_FLIGHT          0x0FD8U
#define RGX_CR_ISP_STATUS                   0x1038U
#define RGX_CR_ISP_STATUS_EOR_MASK          0x00000003U /* Pipe 0+1 EOR on 4-cluster G6430 */

/* PBE (Pixel Back End), TPU, MCU & USC registers */
#define RGX_CR_BIF_PM_CAT_BASE_VCE0         0x1248U
#define RGX_CR_BIF_PM_CAT_BASE_TE0          0x1250U
#define RGX_CR_BIF_PM_CAT_BASE_ALIST0       0x1260U
#define RGX_CR_BIF_PM_CAT_BASE_VCE1         0x1268U
#define RGX_CR_BIF_PM_CAT_BASE_TE1          0x1270U
#define RGX_CR_BIF_PM_CAT_BASE_ALIST1       0x1280U
#define RGX_CR_MCU_FLUSH0                   0x1480U
#define RGX_CR_MCU_FLUSH1                   0x1488U
#define RGX_CR_PBE_WORD0_MRT(n)             (0x1510U + ((n) * 8U))
#define RGX_CR_PBE_WORD1_MRT(n)             (0x1550U + ((n) * 8U))
#define RGX_CR_TPU_CACHE_INVAL              0x1608U
#define RGX_CR_MCU_CACHE_FLUSH              0x1720U
#define RGX_CR_MCU_CACHE_STATUS             0x1728U
#define RGX_CR_MCU_FENCE                    0x1740U
#define RGX_CR_TPU_BORDER_COLOUR_TABLE_3D   0x17A0U
#define RGX_CR_TPU_BORDER_COLOUR_TABLE_CDM  0x17A8U
#define RGX_CR_TPU_FILTER_FLAGS             0x17B8U
#define RGX_CR_USC_CACHE_INVAL              0x4000U
#define RGX_CR_USC_EXEC_BASE_0              0x4008U
#define RGX_CR_USC_EXEC_BASE_1              0x4010U
#define RGX_CR_USC_EXEC_BASE_2              0x4028U
#define RGX_CR_USC_OVERALLOC_TEMP           0x4050U
#define RGX_CR_USC_INIT_HANDSHAKE           0x4068U
#define RGX_CR_USC_PIXEL_OUTPUT_CTRL        0x4070U
#define RGX_CR_USC_CLEAR_REGISTER(n)        (0x4078U + ((n) * 8U))
#define RGX_CR_USC_VIEW_IDX                 0x40A0U

/* BIF_CAT_BASE_INDEX shifts (verified on G6430 1.72.4.12) */
#define RGX_CR_BIF_CAT_BASE_INDEX_TA_SHIFT    0U
#define RGX_CR_BIF_CAT_BASE_INDEX_PIXEL_SHIFT 8U
#define RGX_CR_BIF_CAT_BASE_INDEX_CDM_SHIFT   16U
#define RGX_CR_BIF_CAT_BASE_INDEX_TLA_SHIFT   24U
#define RGX_CR_BIF_CAT_BASE_INDEX_HOST_SHIFT  32U

/* 2D TLA (Tile/2D Accelerator) hardware blitter registers */
#define RGX_CR_TLA_STATUS                   0x0178U
#define RGX_CR_TLA_STATUS_BUSY_EN           0x0000000000000001ULL
#define RGX_CR_TLA_START_CMD_STREAM         0x0180U
#define RGX_CR_TLA_START_CMD_STREAM_PULSE   0x00000001U
#define RGX_CR_TLA_CMD_STREAM               0x0188U

/* Timer */
#define RGX_CR_TIMER                        0x0160U

/* META Slave Port registers (host <-> META debug/control bus) */
#define RGX_CR_META_SP_MSLVDATAX            0x0A00U
#define RGX_CR_META_SP_MSLVDATAT            0x0A08U
#define RGX_CR_META_SP_MSLVCTRL0            0x0A10U
#define RGX_CR_META_SP_MSLVCTRL0_RD_EN      0x00000001U
#define RGX_CR_META_SP_MSLVCTRL1            0x0A18U
#define RGX_CR_META_SP_MSLVCTRL1_READY_EN   0x01000000U
#define RGX_CR_META_SP_MSLVCTRL1_GBLIDLE_EN 0x04000000U
#define RGX_CR_META_SP_MSLVIRQSTATUS        0x0AC8U
#define RGX_CR_META_SP_MSLVIRQSTATUS_VECT2  0x00000004U
#define RGX_CR_META_SP_MSLVIRQSTATUS_VECT2_CLRMSK 0xFFFFFFFBU
#define RGX_CR_META_SP_MSLVIRQENABLE        0x0AD0U
#define RGX_CR_META_SP_MSLVIRQENABLE_EVENT0 0x00000004U
#define RGX_CR_META_SP_MSLVIRQLEVEL         0x0AD8U

#define RGX_CR_MTS_SCHEDULE                 0x0B00U
#define RGX_CR_MTS_INTCTX                   0x0B00U
#define RGX_CR_MTS_BGCTX                    0x0B08U
#define RGX_CR_MTS_GARTEN_WRAPPER_CONFIG    0x0B50U
#define RGX_CR_MTS_GARTEN_IDLE_CTRL_META    0x0000000000000000ULL
#define RGX_CR_MTS_GARTEN_FENCE_ADDR_MASK   0x000000FFFFFFF000ULL
#define RGX_CR_MTS_GARTEN_FENCE_SLCCOH_EN   0x0000000000000100ULL
#define RGX_CR_MTS_GARTEN_FENCE_DM_SHIFT    40U
#define RGX_CR_MTS_GARTEN_FENCE_PC_SHIFT    44U
#define RGX_CR_META_BOOT                    0x0BF8U
#define RGX_CR_META_BOOT_MODE_EN            0x00000001U

/* BIF / GPU 40-bit MMU Page Catalogue & Cache Invalidation */
#define RGX_CR_BIF_CAT_BASE0                0x1200U
#define RGX_CR_BIF_CAT_BASE1                0x1208U
#define RGX_CR_BIF_CAT_BASE_INDEX           0x1240U
#define RGX_CR_BIF_CTRL_INVAL               0x12A0U
#define RGX_CR_BIF_CTRL_INVAL_ALL           0x0000000FU
#define RGX_CR_BIF_CTRL                     0x12A8U
#define RGX_CR_BIF_FAULT_BANK0_MMU_STATUS   0x12B0U
#define RGX_CR_BIF_FAULT_BANK0_REQ_STATUS   0x12B8U
#define RGX_CR_BIF_FAULT_BANK1_MMU_STATUS   0x12C0U
#define RGX_CR_BIF_FAULT_BANK1_REQ_STATUS   0x12C8U
#define RGX_CR_BIF_MMU_STATUS               0x12D0U
#define RGX_CR_BIF_MMU_STATUS_BUSY_EN       0x00000001U
#define RGX_CR_BIFPM_CTRL                   0x1340U
#define RGX_CR_BIFPM_CTRL_INVAL             0x1348U
#define RGX_CR_BIF_FAULT_READ               0x13E0U

/* 3-level 40-bit Rogue BIF MMU entry flags */
#define RGX_MMU_PCE_VALID                   0x00000001U
#define RGX_MMU_PDE_VALID                   0x0000000000000001ULL
#define RGX_MMU_PTE_VALID                   0x0000000000000001ULL
#define RGX_MMU_PTE_READ_ONLY               0x0000000000000002ULL
#define RGX_MMU_PTE_CC                      0x0000000000000004ULL
#define RGX_MMU_PTE_SLC_BYPASS              0x0000000000000008ULL

/* SLC cache control */
#define RGX_CR_SLC_CTRL_MISC                0x3800U
#define RGX_CR_SLC_CTRL_FLUSH_INVAL         0x3818U
#define RGX_CR_SLC_CTRL_FLUSH_INVAL_ALL     0x00000001U
#define RGX_CR_SLC_STATUS0                  0x3820U
#define RGX_CR_SLC_STATUS0_PENDING_MASK     0x00000007U
#define RGX_CR_SLC_CTRL_BYPASS              0x3828U
#define RGX_CR_SLC_CTRL_BYPASS_BYP_CC_EN    0x00100000U
#define RGX_CR_SLC_CTRL_BYPASS_BYP_CC_N_EN  0x00200000U

/* META internal memory-mapped registers (accessed by META directly or via Slave Port) */
#define META_CR_T0ENABLE                    0x04800000U
#define META_CR_T0STATUS                    0x04800010U
#define META_CR_T0DEFR                      0x048000A0U
#define META_CR_TXCLKCTRL                   0x048000B0U
#define META_CR_T0PRIVEXT                   0x048000E8U
#define META_CR_TXPRIVEXT_MINIM_EN          0x00000080U
#define META_CR_TXUXXRXDT                   0x0480FFF0U
#define META_CR_TXUXXRXRQ                   0x0480FFF8U
#define META_CR_TXUXXRXRQ_DREADY_BIT        0x80000000U
#define META_CR_TXUXXRXRQ_RDnWR_BIT         0x00010000U

#define META_CORE_REG(thr, reg, unit)       (((thr) << 12) | ((reg) << 4) | (unit))
#define META_UNIT_D0                        0x1U
#define META_UNIT_D1                        0x2U
#define META_UNIT_A0                        0x3U
#define META_UNIT_A1                        0x4U
#define META_UNIT_PC                        0x5U

#define META_COREREG_T0_SP                  META_CORE_REG(0, 0, META_UNIT_A0)
#define META_COREREG_T0_A1GBP               META_CORE_REG(0, 1, META_UNIT_A1)
#define META_COREREG_T0_D1AR1               META_CORE_REG(0, 3, META_UNIT_D1)
#define META_COREREG_T0_PC                  META_CORE_REG(0, 0, META_UNIT_PC)

#define META_CR_SYSC_DCACHE_FLUSH           0x04830010U
#define META_CR_MMCU_DCACHE_CTRL            0x04830018U
#define META_CR_MMCU_ICACHE_CTRL            0x04830020U
#define META_CR_MMCU_XCACHE_CTRL_HITS_EN    0x00000001U
#define META_CR_SYSC_JTAG_THREAD            0x04830030U
#define META_CR_SYSC_JTAG_PRIV_EN           0x00000004U
#define META_CR_SYSC_DCPART(n)              (0x04830200U + (n) * 8U)
#define META_CR_SYSC_ICPART(n)              (0x04830220U + (n) * 8U)
#define META_CR_SYSC_DCPARTX_CACHED_WR_EN   0x80000000U
#define META_CR_SYSC_XCPARTX_FULL_CACHE     0x0000000FU
#define META_CR_MMCU_LOCAL_EBCTRL           0x04830600U
#define META_CR_MMCU_LOCAL_EBCTRL_ICWIN     0x0000C000U
#define META_CR_MMCU_LOCAL_EBCTRL_DCWIN     0x000000C0U
#define META_CR_CORE_ID                     0x04831000U

#define META_EVT_CACHE_FLUSH                0x040000C0U

#define META_CR_MMCU_SEGMENT_BASE(n)        (0x04850000U + (n) * 0x10U)
#define META_CR_MMCU_SEGMENT_LIMIT(n)       (0x04850004U + (n) * 0x10U)
#define META_CR_MMCU_SEGMENT_OUTA0(n)       (0x04850008U + (n) * 0x10U)
#define META_CR_MMCU_SEGMENT_OUTA1(n)       (0x0485000CU + (n) * 0x10U)

#define META_SEGMMU_ALLTHRS_WRITEABLE       0x00000F02U
#define META_MEM_GLOBAL_RANGE_BIT           0x80000000U

/* Direct-mapped META access window to RGX CR registers:
 * Verified on live G6430 (MTP218) silicon: LINSYSCUSTOM_BASE (0x02000000) + offset
 * maps the PowerVR Rogue CR register bank ([0x02000018] == 0x011b040c).
 */
#define META_RGX_CR_BASE                    0x02000000U

/* META hardware trigger vector registers (for asserting MSLVIRQSTATUS_TRIGVECT2) */
#define META_CR_HWSTATMETA                  0x04820000U
#define META_CR_HWSTATEXT                   0x04820010U
#define META_CR_HWLEVELEXT                  0x04820030U
#define META_CR_HWMASKEXT                   0x04820050U
#define META_CR_HWVEC0EXT(n)                (0x04820700U + ((n) * 8U))
#define META_TRIGVECT_HOST_IRQ              0x2U /* Routes to MSLVIRQSTATUS_TRIGVECT2 */

/* META write-combiner & memory fence event addresses */
#define META_EVT_WR_COMBINE_FLUSH           0x04000100U
#define META_EVT_WR_FENCE                   0x04000140U

#endif /* OPEN_ROGUE_CR_H */
