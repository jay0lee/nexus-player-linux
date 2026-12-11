/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * meta_io.h - Low-level MMIO, memory barrier, and IRQ helpers for META 2.1.
 */
#ifndef OPEN_ROGUE_META_IO_H
#define OPEN_ROGUE_META_IO_H

#include "rogue_cr.h"
#include "open_rogue_fwif.h"

static inline fw_u32 meta_read32(fw_u32 addr)
{
	return *(volatile fw_u32 *)addr;
}

static inline void meta_write32(fw_u32 addr, fw_u32 val)
{
	*(volatile fw_u32 *)addr = val;
}

/* Flush META write combiner and issue system memory fence */
static inline void meta_mb(void)
{
	__asm__ __volatile__("" ::: "memory");
	meta_write32(META_EVT_WR_COMBINE_FLUSH, 0);
	meta_write32(META_EVT_WR_FENCE, 0);
	(void)meta_read32(META_CR_SYSC_JTAG_THREAD);
	__asm__ __volatile__("" ::: "memory");
}

/* Read/Write PowerVR Rogue CR registers via META's 0x02000000 window */
static inline fw_u32 rgx_cr_read32(fw_u32 cr_off)
{
	return meta_read32(META_RGX_CR_BASE + cr_off);
}

static inline void rgx_cr_write32(fw_u32 cr_off, fw_u32 val)
{
	meta_write32(META_RGX_CR_BASE + cr_off, val);
}

static inline fw_u64 rgx_cr_read64(fw_u32 cr_off)
{
	return *(volatile fw_u64 *)(META_RGX_CR_BASE + cr_off);
}

static inline void rgx_cr_write64(fw_u32 cr_off, fw_u64 val)
{
	*(volatile fw_u64 *)(META_RGX_CR_BASE + cr_off) = val;
}

/* Assert TRIGVECT2 to raise an interrupt on the host (MSLVIRQSTATUS bit 2) */
static inline void meta_raise_host_irq(void)
{
	meta_mb();
	/* Route external software trigger 0 to TRIGVECT2 (2) and pulse it,
	 * and also write MSLVIRQSTATUS directly via the RGX CR window.
	 */
	meta_write32(META_CR_HWLEVELEXT, 0x0U);
	meta_write32(META_CR_HWVEC0EXT(0), META_TRIGVECT_HOST_IRQ);
	meta_write32(META_CR_HWMASKEXT, 0x1U);
	meta_write32(META_CR_HWSTATEXT, 0x1U);
	rgx_cr_write32(RGX_CR_META_SP_MSLVIRQSTATUS, RGX_CR_META_SP_MSLVIRQSTATUS_VECT2);
}

#endif /* OPEN_ROGUE_META_IO_H */
