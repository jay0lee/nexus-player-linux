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
#define RGX_CR_EVENT_STATUS_TLA_COMPLETE    0x00000001U
#define RGX_CR_EVENT_CLEAR                  0x0138U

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
