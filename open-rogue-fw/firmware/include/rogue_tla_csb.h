/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * rogue_tla_csb.h - Clean-room PowerVR Rogue 2D TLA Control Stream (CSB) builder.
 *
 * Encodes 64-bit hardware command packets for the PowerVR Rogue TLA 2D engine
 * (Destination Surface, Source Surface, Source Offset, Blit/Fill Control +
 * ROP4/Colour + Rectangle, Fence, and Flush).
 */
#ifndef OPEN_ROGUE_TLA_CSB_H
#define OPEN_ROGUE_TLA_CSB_H

#include "open_rogue_fwif.h"

/* 64-bit TLA CSB packet block headers (top nibble [63:60]) */
#define ROGUE_TLA_HDR_SRC_OFFSET    (0x2ULL << 60)
#define ROGUE_TLA_HDR_TWIDDLED_SIZE (0x3ULL << 60)
#define ROGUE_TLA_HDR_PAT_OFFSET    (0x5ULL << 60)
#define ROGUE_TLA_HDR_SRC_SURFACE   (0x7ULL << 60)
#define ROGUE_TLA_HDR_DST_SURFACE   (0x8ULL << 60)
#define ROGUE_TLA_HDR_PAT_SURFACE   (0x9ULL << 60)
#define ROGUE_TLA_HDR_BLIT_CTRL     (0xDULL << 60)
#define ROGUE_TLA_HDR_FENCE         (0xEULL << 60)
#define ROGUE_TLA_HDR_FLUSH         (0xFULL << 60)

/* Surface pixel format codes (bits [27:23] of SRC/DST surface word 0) */
#define ROGUE_TLA_PIXFMT_U8         0x04U
#define ROGUE_TLA_PIXFMT_RGB565     0x05U
#define ROGUE_TLA_PIXFMT_ARGB1555   0x06U
#define ROGUE_TLA_PIXFMT_ARGB4444   0x07U
#define ROGUE_TLA_PIXFMT_ARGB8888   0x0DU /* 32bpp BGRA8888 / RGBA8888 */

/* Surface layout flags */
#define ROGUE_TLA_SURF_STRIDED      0x00000000ULL
#define ROGUE_TLA_SURF_TWIDDLED     0x20000000ULL

/* Blit control word 0 flags */
#define ROGUE_TLA_CTRL_FILL_EN      0x00000001ULL /* Solid colour fill into pattern channel */
#define ROGUE_TLA_CTRL_COPY_TL2BR   0x00000000ULL /* Top-left -> bottom-right (default) */
#define ROGUE_TLA_CTRL_COPY_BR2TL   0x00000100ULL /* Bottom-right -> top-left (dx>0, dy>0) */
#define ROGUE_TLA_CTRL_COPY_TR2BL   0x00000200ULL /* Top-right -> bottom-left (dx>0, dy<=0) */
#define ROGUE_TLA_CTRL_COPY_BL2TR   0x00000300ULL /* Bottom-left -> top-right (dx<=0, dy>0) */
#define ROGUE_TLA_CTRL_DST_PRESENT  0x00010000ULL /* Destination surface readback active */
#define ROGUE_TLA_CTRL_ROP_EN       0x00020000ULL /* Standard BLIT_CTRL enable bit */
#define ROGUE_TLA_CTRL_SRC_PRESENT  0x00080000ULL /* Source surface read active */

/* Standard 16-bit ROP4 codes */
#define ROGUE_TLA_ROP4_COPY_SRC     0xCCCCU
#define ROGUE_TLA_ROP4_COPY_PAT     0xF0F0U

/* Pack 15-bit X, Y, Width, Height into a 64-bit TLA rectangle word */
static inline fw_u64 rogue_tla_pack_rect(fw_u32 x, fw_u32 y, fw_u32 w, fw_u32 h)
{
	return (((fw_u64)(w & 0x7FFFU)) << 45) |
	       (((fw_u64)(h & 0x7FFFU)) << 30) |
	       (((fw_u64)(x & 0x7FFFU)) << 15) |
	       ((fw_u64)(y & 0x7FFFU));
}

static inline fw_u32 rogue_tla_emit_dst_surface(fw_u64 *cs, fw_u32 idx,
						fw_u64 dst_dev_vaddr,
						fw_u32 stride_bytes,
						fw_u32 pixfmt)
{
	cs[idx++] = ROGUE_TLA_HDR_DST_SURFACE |
		    ROGUE_TLA_SURF_STRIDED |
		    (((fw_u64)(pixfmt & 0x1FU)) << 23) |
		    ((fw_u64)(stride_bytes & 0x7FFFFFU));
	cs[idx++] = dst_dev_vaddr & 0x000000FFFFFFFFFFULL;
	return idx;
}

static inline fw_u32 rogue_tla_emit_src_surface(fw_u64 *cs, fw_u32 idx,
						fw_u64 src_dev_vaddr,
						fw_u32 stride_bytes,
						fw_u32 pixfmt)
{
	cs[idx++] = ROGUE_TLA_HDR_SRC_SURFACE |
		    ROGUE_TLA_SURF_STRIDED |
		    (((fw_u64)(pixfmt & 0x1FU)) << 23) |
		    ((fw_u64)(stride_bytes & 0x7FFFFFU));
	cs[idx++] = src_dev_vaddr & 0x000000FFFFFFFFFFULL;
	return idx;
}

static inline fw_u32 rogue_tla_emit_src_rect(fw_u64 *cs, fw_u32 idx,
					     fw_u32 src_x, fw_u32 src_y,
					     fw_u32 src_w, fw_u32 src_h)
{
	cs[idx++] = ROGUE_TLA_HDR_SRC_OFFSET |
		    rogue_tla_pack_rect(src_x, src_y, src_w, src_h);
	return idx;
}

static inline fw_u32 rogue_tla_emit_fill_rect(fw_u64 *cs, fw_u32 idx,
					      fw_u32 dst_x, fw_u32 dst_y,
					      fw_u32 w, fw_u32 h,
					      fw_u32 argb_colour)
{
	cs[idx++] = ROGUE_TLA_HDR_BLIT_CTRL |
		    ROGUE_TLA_CTRL_ROP_EN |
		    ROGUE_TLA_CTRL_FILL_EN;
	cs[idx++] = (((fw_u64)argb_colour) << 16) | ROGUE_TLA_ROP4_COPY_PAT;
	cs[idx++] = rogue_tla_pack_rect(dst_x, dst_y, w, h);
	return idx;
}

static inline fw_u32 rogue_tla_emit_copy_rect(fw_u64 *cs, fw_u32 idx,
					      fw_u32 dst_x, fw_u32 dst_y,
					      fw_u32 w, fw_u32 h)
{
	cs[idx++] = ROGUE_TLA_HDR_BLIT_CTRL |
		    ROGUE_TLA_CTRL_ROP_EN |
		    ROGUE_TLA_CTRL_SRC_PRESENT;
	cs[idx++] = (fw_u64)ROGUE_TLA_ROP4_COPY_SRC;
	cs[idx++] = rogue_tla_pack_rect(dst_x, dst_y, w, h);
	return idx;
}

/*
 * Overlap-safe source->destination rectangle copy (emits SRC_OFFSET + BLIT_CTRL).
 * Automatically selects hardware TLA scan direction when same_surface != 0.
 */
static inline fw_u32 rogue_tla_emit_copy_ordered(fw_u64 *cs, fw_u32 idx,
						 fw_u32 src_x, fw_u32 src_y,
						 fw_u32 dst_x, fw_u32 dst_y,
						 fw_u32 w, fw_u32 h,
						 int same_surface)
{
	fw_u64 dir_flag = ROGUE_TLA_CTRL_COPY_TL2BR;
	fw_u32 sx = src_x, sy = src_y, dx = dst_x, dy = dst_y;

	if (same_surface && w > 0U && h > 0U) {
		int move_right = (dst_x > src_x) && (dst_x < src_x + w);
		int move_down  = (dst_y > src_y) && (dst_y < src_y + h);

		if (move_right && move_down) {
			dir_flag = ROGUE_TLA_CTRL_COPY_BR2TL;
			sx += w - 1U;
			sy += h - 1U;
			dx += w - 1U;
			dy += h - 1U;
		} else if (move_right) {
			dir_flag = ROGUE_TLA_CTRL_COPY_TR2BL;
			sx += w - 1U;
			dx += w - 1U;
		} else if (move_down) {
			dir_flag = ROGUE_TLA_CTRL_COPY_BL2TR;
			sy += h - 1U;
			dy += h - 1U;
		}
	}

	cs[idx++] = ROGUE_TLA_HDR_SRC_OFFSET | rogue_tla_pack_rect(sx, sy, w, h);
	cs[idx++] = ROGUE_TLA_HDR_BLIT_CTRL |
		    ROGUE_TLA_CTRL_ROP_EN |
		    ROGUE_TLA_CTRL_SRC_PRESENT |
		    dir_flag;
	cs[idx++] = (fw_u64)ROGUE_TLA_ROP4_COPY_SRC;
	cs[idx++] = rogue_tla_pack_rect(dx, dy, w, h);
	return idx;
}

static inline fw_u32 rogue_tla_emit_fence(fw_u64 *cs, fw_u32 idx)
{
	cs[idx++] = ROGUE_TLA_HDR_FENCE;
	return idx;
}

static inline fw_u32 rogue_tla_emit_flush(fw_u64 *cs, fw_u32 idx)
{
	cs[idx++] = ROGUE_TLA_HDR_FLUSH;
	return idx;
}

#endif /* OPEN_ROGUE_TLA_CSB_H */
