// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_drv.c - Clean-room Xorg 21.1+ EXA 2D + Atomic KMS Driver for
 * ASUS/Google Nexus Player (PowerVR G6430 1.72.4.12 + open-rogue-fw).
 *
 * Architecture (v1.1 - Tier B Atomic KMS + Hardware Cursor + EXA 2D):
 *   - Allocates a 32 MiB Write-Back cached GEM BO from fugu_rgx_drm.ko mapped
 *     into the PowerVR G6430 40-bit BIF MMU:
 *       * Offset 0 .. 8.29 MiB   : Primary 1920x1080 32bpp X11 screen pixmap
 *       * Offset 8.29 .. 32 MiB  : EXA linear offscreen pixmap pool (~23.7 MiB)
 *   - Allocates double-buffered PSB_GTT scanout GEM framebuffers on Atomic KMS
 *     (/dev/dri/card0) for tear-free 60 Hz hardware PCI-MSI VBlank page-flips
 *     (automatically falling back to FUGU_HANDLE_SCANOUT if enable_kms=0).
 *   - Drives Intel Moorefield's dedicated 64x64 ARGB8888 Hardware Cursor Plane
 *     (CURBCNTR 0x700C0) via drmModeSetCursor / drmModeMoveCursor for both
 *     Xcursor ARGB and classic 2-color X11 bitmap cursors, eliminating all
 *     software cursor PrepareAccess/clflush overhead.
 *   - Accelerates X11 2D Solid fills, window/pixmap Copies, 4-direction
 *     overlapping terminal/window Scrolls, and all 16 X11 raster ops (GXclear
 *     through GXset) via batched hardware PowerVR G6430 TLA command streams.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <xorg-server.h>
#include <xf86.h>
#include <xf86_OSproc.h>
#include <xf86cmap.h>
#include <xf86Cursor.h>
#include <xf86platformBus.h>
#include <pciaccess.h>
#include <cursorstr.h>
#include <fb.h>
#include <fbdevhw.h>
#include <micmap.h>
#include <mipointer.h>
#include <damage.h>
#include <exa.h>

#include <drm/drm.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "fugu_rgx_drm.h"

#define FUGU_DRIVER_NAME        "fugu"
#define FUGU_MODULE_NAME        "fugu"
#define FUGU_DRIVER_VERSION     1100
#define FUGU_VRAM_POOL_BYTES    (32U * 1024U * 1024U)
#define FUGU_CURSOR_W           64U
#define FUGU_CURSOR_H           64U
#define FUGU_CURSOR_BYTES       (FUGU_CURSOR_W * FUGU_CURSOR_H * 4U)
#define FUGU_MONO_CURSOR_BYTES  ((FUGU_CURSOR_W * FUGU_CURSOR_H) / 4U)
#define FUGU_BATCH_CAP          512U
#define FUGU_ALIGN(x, a)        (((x) + ((a) - 1U)) & ~((a) - 1U))

enum {
	OPT_FBDEV = 0,
	OPT_RENDERDEV,
	OPT_HWCURSOR,
	OPT_VSYNC,
	OPT_DEBUG_STATS,
};

static const OptionInfoRec FuguOptions[] = {
	{ OPT_FBDEV,       "fbdev",      OPTV_STRING,  {0}, FALSE },
	{ OPT_RENDERDEV,   "RenderDev",  OPTV_STRING,  {0}, FALSE },
	{ OPT_HWCURSOR,    "HWCursor",   OPTV_BOOLEAN, {0}, FALSE },
	{ OPT_VSYNC,       "VSync",      OPTV_BOOLEAN, {0}, FALSE },
	{ OPT_DEBUG_STATS, "DebugStats", OPTV_BOOLEAN, {0}, FALSE },
	{ -1,              NULL,         OPTV_NONE,    {0}, FALSE }
};

/* All 16 X11 GX* raster ops mapped to 16-bit Rogue TLA ROP4 codes */
static const uint16_t fugu_rop4_solid[16] = {
	0x0000U, /* GXclear        : 0       */
	0xA0A0U, /* GXand          : P & D   */
	0x5050U, /* GXandReverse   : P & ~D  */
	0xF0F0U, /* GXcopy         : P       */
	0x0A0AU, /* GXandInverted  : ~P & D  */
	0xAAAAU, /* GXnoop         : D       */
	0x5A5AU, /* GXxor          : P ^ D   */
	0xFAFAU, /* GXor           : P | D   */
	0x0505U, /* GXnor          : ~(P|D)  */
	0xA5A5U, /* GXequiv        : ~P ^ D  */
	0x5555U, /* GXinvert       : ~D      */
	0xF5F5U, /* GXorReverse    : P | ~D  */
	0x0F0FU, /* GXcopyInverted : ~P      */
	0xAFAFU, /* GXorInverted   : ~P | D  */
	0x5F5FU, /* GXnand         : ~(P&D)  */
	0xFFFFU, /* GXset          : 1       */
};

static const uint16_t fugu_rop4_copy[16] = {
	0x0000U, /* GXclear        : 0       */
	0x8888U, /* GXand          : S & D   */
	0x4444U, /* GXandReverse   : S & ~D  */
	0xCCCCU, /* GXcopy         : S       */
	0x2222U, /* GXandInverted  : ~S & D  */
	0xAAAAU, /* GXnoop         : D       */
	0x6666U, /* GXxor          : S ^ D   */
	0xEEEEU, /* GXor           : S | D   */
	0x1111U, /* GXnor          : ~(S|D)  */
	0x9999U, /* GXequiv        : ~S ^ D  */
	0x5555U, /* GXinvert       : ~D      */
	0xDDDDU, /* GXorReverse    : S | ~D  */
	0x3333U, /* GXcopyInverted : ~S      */
	0xBBBBU, /* GXorInverted   : ~S | D  */
	0x7777U, /* GXnand         : ~(S&D)  */
	0xFFFFU, /* GXset          : 1       */
};

typedef struct {
	OptionInfoPtr Options;
	EntityInfoPtr pEnt;

	int drm_fd;
	struct drm_fugu_get_info hw_info;

	uint32_t vram_handle;
	uint64_t vram_size;
	uint8_t *vram_map;
	uint32_t line_length;

	Bool hw_cursor_opt;
	Bool vsync;
	Bool debug_stats;
	uint64_t last_vsync_us;

	/* Atomic KMS double-buffered PSB_GTT scanout state */
	Bool used_fbdevhw;
	Bool kms_active;
	Bool drm_master;
	uint32_t kms_crtc_id;
	uint32_t kms_conn_id;
	drmModeModeInfo kms_mode;
	drmModeCrtcPtr orig_crtc;
	uint32_t scanout_handle[2];
	uint32_t scanout_fb_id[2];
	uint32_t scanout_pitch;
	uint64_t scanout_bo_size;
	int front_idx;
	Bool prev_box_valid;
	int prev_x1, prev_y1, prev_x2, prev_y2;

	/* Moorefield 64x64 ARGB8888 Hardware Cursor state */
	xf86CursorInfoPtr cursor_info;
	uint32_t cursor_handle;
	uint64_t cursor_bo_size;
	uint32_t *cursor_map;
	Bool cursor_visible;
	Bool cursor_is_argb;
	int cursor_x, cursor_y;
	uint32_t cursor_fg, cursor_bg;
	uint8_t cursor_mono_bits[FUGU_MONO_CURSOR_BYTES];

	ExaDriverPtr pExa;
	DamagePtr damage;
	Bool root_damage_registered;

	/* Direct low-level screen pixmap (offset 0) dirty box */
	Bool screen_box_dirty;
	int scr_x1, scr_y1, scr_x2, scr_y2;

	/* Active PrepareSolid / PrepareCopy state */
	uint32_t cur_dst_off;
	uint32_t cur_dst_pitch;
	uint32_t cur_src_off;
	uint32_t cur_src_pitch;
	uint32_t cur_fg;
	uint16_t cur_rop4;

	/* Queued TLA 2D operations */
	struct drm_fugu_2d_op batch[FUGU_BATCH_CAP];
	uint32_t batch_count;

	/* CPU <-> GPU WB cache coherency tracking */
	Bool cpu_dirty;
	Bool cpu_screen_dirty;
	uint64_t cpu_dirty_min;
	uint64_t cpu_dirty_max;
	Bool gpu_dirty;
	uint64_t gpu_dirty_min;
	uint64_t gpu_dirty_max;

	/* Telemetry counters */
	uint64_t stat_solid_ops;
	uint64_t stat_copy_ops;
	uint64_t stat_scanout_blits;
	uint64_t stat_page_flips;

	/* Wrapped Xorg screen callbacks */
	CloseScreenProcPtr CloseScreen;
	CreateScreenResourcesProcPtr CreateScreenResources;
	ScreenBlockHandlerProcPtr BlockHandler;
} FuguRec, *FuguPtr;

#define FUGU_PTR(p) ((FuguPtr)((p)->driverPrivate))

static uint64_t
fugu_now_us(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
}

static void
fugu_cpu_sync_range(FuguPtr fPtr, uint64_t off, uint64_t len)
{
	struct drm_fugu_gem_cpu_sync sync;

	if (!len || off >= fPtr->vram_size)
		return;
	if (off + len > fPtr->vram_size)
		len = fPtr->vram_size - off;

	memset(&sync, 0, sizeof(sync));
	sync.handle = fPtr->vram_handle;
	sync.offset = off;
	sync.length = len;
	(void)ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_GEM_CPU_SYNC, &sync);
}

static void
fugu_mark_cpu_dirty(FuguPtr fPtr, uint64_t off, uint64_t len)
{
	uint64_t end = off + len;

	if (!len)
		return;
	if (end > fPtr->vram_size)
		end = fPtr->vram_size;
	if (!fPtr->cpu_dirty) {
		fPtr->cpu_dirty = TRUE;
		fPtr->cpu_dirty_min = off;
		fPtr->cpu_dirty_max = end;
	} else {
		if (off < fPtr->cpu_dirty_min)
			fPtr->cpu_dirty_min = off;
		if (end > fPtr->cpu_dirty_max)
			fPtr->cpu_dirty_max = end;
	}
}

static void
fugu_mark_gpu_dirty(FuguPtr fPtr, uint64_t off, uint64_t len)
{
	uint64_t end = off + len;

	if (!len)
		return;
	if (end > fPtr->vram_size)
		end = fPtr->vram_size;
	if (!fPtr->gpu_dirty) {
		fPtr->gpu_dirty = TRUE;
		fPtr->gpu_dirty_min = off;
		fPtr->gpu_dirty_max = end;
	} else {
		if (off < fPtr->gpu_dirty_min)
			fPtr->gpu_dirty_min = off;
		if (end > fPtr->gpu_dirty_max)
			fPtr->gpu_dirty_max = end;
	}
}

static void
fugu_sync_gpu_for_cpu(FuguPtr fPtr, uint64_t off, uint64_t len)
{
	uint64_t end, s, e;

	if (!fPtr->gpu_dirty || !len)
		return;
	end = off + len;
	s = (off > fPtr->gpu_dirty_min) ? off : fPtr->gpu_dirty_min;
	e = (end < fPtr->gpu_dirty_max) ? end : fPtr->gpu_dirty_max;
	if (e <= s)
		return;

	fugu_cpu_sync_range(fPtr, s, e - s);
	if (off <= fPtr->gpu_dirty_min && end >= fPtr->gpu_dirty_max) {
		fPtr->gpu_dirty = FALSE;
	} else if (off <= fPtr->gpu_dirty_min && end > fPtr->gpu_dirty_min) {
		fPtr->gpu_dirty_min = end;
	} else if (off < fPtr->gpu_dirty_max && end >= fPtr->gpu_dirty_max) {
		fPtr->gpu_dirty_max = off;
	}
}

static void
fugu_mark_screen_box(FuguPtr fPtr, int x1, int y1, int x2, int y2)
{
	if (x2 <= x1 || y2 <= y1)
		return;
	if (!fPtr->screen_box_dirty) {
		fPtr->screen_box_dirty = TRUE;
		fPtr->scr_x1 = x1;
		fPtr->scr_y1 = y1;
		fPtr->scr_x2 = x2;
		fPtr->scr_y2 = y2;
	} else {
		if (x1 < fPtr->scr_x1)
			fPtr->scr_x1 = x1;
		if (y1 < fPtr->scr_y1)
			fPtr->scr_y1 = y1;
		if (x2 > fPtr->scr_x2)
			fPtr->scr_x2 = x2;
		if (y2 > fPtr->scr_y2)
			fPtr->scr_y2 = y2;
	}
}

static void
fugu_flush_cpu_dirty(FuguPtr fPtr)
{
	if (fPtr->cpu_screen_dirty) {
		uint64_t y1 = 0, y2 = fPtr->hw_info.scanout_height ? fPtr->hw_info.scanout_height : 1080U;

		if (fPtr->damage && RegionNotEmpty(DamageRegion(fPtr->damage))) {
			BoxPtr ext = RegionExtents(DamageRegion(fPtr->damage));

			if (ext->y2 > ext->y1 && ext->y1 >= 0) {
				y1 = (uint64_t)ext->y1;
				y2 = (uint64_t)ext->y2;
			}
		}
		fugu_cpu_sync_range(fPtr, y1 * fPtr->line_length,
				    (y2 - y1) * fPtr->line_length);
		fPtr->cpu_screen_dirty = FALSE;
	}
	if (!fPtr->cpu_dirty)
		return;
	fugu_cpu_sync_range(fPtr, fPtr->cpu_dirty_min,
			    fPtr->cpu_dirty_max - fPtr->cpu_dirty_min);
	fPtr->cpu_dirty = FALSE;
}

static void
fugu_flush_batch(FuguPtr fPtr)
{
	struct drm_fugu_tla_submit sub;

	if (!fPtr->batch_count)
		return;

	fugu_flush_cpu_dirty(fPtr);

	memset(&sub, 0, sizeof(sub));
	sub.ops_ptr = (uint64_t)(uintptr_t)fPtr->batch;
	sub.num_ops = fPtr->batch_count;
	sub.flags = 0;

	(void)ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_TLA_SUBMIT, &sub);
	fPtr->batch_count = 0;
}

static void
fugu_page_flip_handler(int fd, unsigned int frame,
		       unsigned int sec, unsigned int usec, void *data)
{
	int *done = (int *)data;

	(void)fd;
	(void)frame;
	(void)sec;
	(void)usec;
	if (done)
		*done = 1;
}

static void
fugu_fill_blit_op(struct drm_fugu_2d_op *op, uint32_t dst_handle, uint32_t dst_stride,
		  uint32_t src_handle, uint32_t src_stride,
		  int x1, int y1, int x2, int y2)
{
	memset(op, 0, sizeof(*op));
	op->op = FUGU_2D_OP_BLIT;
	op->fmt = FUGU_PIXFMT_ARGB8888;
	op->dst_handle = dst_handle;
	op->src_handle = src_handle;
	op->dst_offset = 0;
	op->src_offset = 0;
	op->dst_stride = dst_stride;
	op->src_stride = src_stride;
	op->src_x = (uint32_t)x1;
	op->src_y = (uint32_t)y1;
	op->dst_x = (uint32_t)x1;
	op->dst_y = (uint32_t)y1;
	op->w = (uint32_t)(x2 - x1);
	op->h = (uint32_t)(y2 - y1);
}

static void
fugu_present_box(ScrnInfoPtr pScrn, int x1, int y1, int x2, int y2, Bool allow_vsync)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);
	struct drm_fugu_2d_op ops[2];
	struct drm_fugu_tla_submit sub;
	uint32_t num_ops = 0;

	if (x1 < 0)
		x1 = 0;
	if (y1 < 0)
		y1 = 0;
	if (x2 > pScrn->virtualX)
		x2 = pScrn->virtualX;
	if (y2 > pScrn->virtualY)
		y2 = pScrn->virtualY;
	if (x2 <= x1 || y2 <= y1)
		return;

	fugu_flush_batch(fPtr);
	fugu_flush_cpu_dirty(fPtr);

	if (fPtr->kms_active) {
		int back = fPtr->front_idx ^ 1;

		if (fPtr->prev_box_valid) {
			if (fPtr->prev_x1 >= x1 && fPtr->prev_y1 >= y1 &&
			    fPtr->prev_x2 <= x2 && fPtr->prev_y2 <= y2) {
				fugu_fill_blit_op(&ops[num_ops++],
						  fPtr->scanout_handle[back],
						  fPtr->scanout_pitch,
						  fPtr->vram_handle,
						  fPtr->line_length,
						  x1, y1, x2, y2);
			} else if (x1 >= fPtr->prev_x1 && y1 >= fPtr->prev_y1 &&
				   x2 <= fPtr->prev_x2 && y2 <= fPtr->prev_y2) {
				fugu_fill_blit_op(&ops[num_ops++],
						  fPtr->scanout_handle[back],
						  fPtr->scanout_pitch,
						  fPtr->vram_handle,
						  fPtr->line_length,
						  fPtr->prev_x1, fPtr->prev_y1,
						  fPtr->prev_x2, fPtr->prev_y2);
			} else {
				fugu_fill_blit_op(&ops[num_ops++],
						  fPtr->scanout_handle[back],
						  fPtr->scanout_pitch,
						  fPtr->vram_handle,
						  fPtr->line_length,
						  fPtr->prev_x1, fPtr->prev_y1,
						  fPtr->prev_x2, fPtr->prev_y2);
				fugu_fill_blit_op(&ops[num_ops++],
						  fPtr->scanout_handle[back],
						  fPtr->scanout_pitch,
						  fPtr->vram_handle,
						  fPtr->line_length,
						  x1, y1, x2, y2);
			}
		} else {
			fugu_fill_blit_op(&ops[num_ops++],
					  fPtr->scanout_handle[back],
					  fPtr->scanout_pitch,
					  fPtr->vram_handle,
					  fPtr->line_length,
					  x1, y1, x2, y2);
		}

		memset(&sub, 0, sizeof(sub));
		sub.ops_ptr = (uint64_t)(uintptr_t)ops;
		sub.num_ops = num_ops;
		sub.flags = 0;
		(void)ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_TLA_SUBMIT, &sub);
		fPtr->stat_scanout_blits += num_ops;

		if (allow_vsync && fPtr->vsync) {
			int flip_done = 0;
			int ret;

			ret = drmModePageFlip(fPtr->drm_fd, fPtr->kms_crtc_id,
					      fPtr->scanout_fb_id[back],
					      DRM_MODE_PAGE_FLIP_EVENT, &flip_done);
			if (ret == 0) {
				drmEventContext evctx;
				struct pollfd pfd;

				memset(&evctx, 0, sizeof(evctx));
				evctx.version = 2;
				evctx.page_flip_handler = fugu_page_flip_handler;
				pfd.fd = fPtr->drm_fd;
				pfd.events = POLLIN;

				while (!flip_done) {
					int pr = poll(&pfd, 1, 50);

					if (pr <= 0)
						break;
					if (pfd.revents & POLLIN)
						drmHandleEvent(fPtr->drm_fd, &evctx);
				}
				fPtr->stat_page_flips++;
				fPtr->last_vsync_us = fugu_now_us();
			} else {
				(void)drmModeSetCrtc(fPtr->drm_fd, fPtr->kms_crtc_id,
						     fPtr->scanout_fb_id[back], 0, 0,
						     &fPtr->kms_conn_id, 1,
						     &fPtr->kms_mode);
			}
		} else {
			(void)drmModeSetCrtc(fPtr->drm_fd, fPtr->kms_crtc_id,
					     fPtr->scanout_fb_id[back], 0, 0,
					     &fPtr->kms_conn_id, 1,
					     &fPtr->kms_mode);
		}

		fPtr->front_idx = back;
		fPtr->prev_x1 = x1;
		fPtr->prev_y1 = y1;
		fPtr->prev_x2 = x2;
		fPtr->prev_y2 = y2;
		fPtr->prev_box_valid = TRUE;
		return;
	}

	/* Fallback path when enable_kms=0 (Tier A FUGU_HANDLE_SCANOUT) */
	{
		uint32_t flags = 0;

		if (allow_vsync && fPtr->vsync) {
			uint64_t now = fugu_now_us();

			if (now - fPtr->last_vsync_us >= 12000ULL) {
				flags |= FUGU_SUBMIT_WAIT_VBLANK;
				fPtr->last_vsync_us = now;
			}
		}

		fugu_fill_blit_op(&ops[0], FUGU_HANDLE_SCANOUT,
				  fPtr->hw_info.scanout_stride,
				  fPtr->vram_handle, fPtr->line_length,
				  x1, y1, x2, y2);

		memset(&sub, 0, sizeof(sub));
		sub.ops_ptr = (uint64_t)(uintptr_t)&ops[0];
		sub.num_ops = 1;
		sub.flags = flags;
		(void)ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_TLA_SUBMIT, &sub);
		fPtr->stat_scanout_blits++;
	}
}

static void
fugu_present_damage(ScrnInfoPtr pScrn)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);
	RegionPtr pRegion;

	if (!pScrn->vtSema)
		return;

	fugu_flush_batch(fPtr);

	if (fPtr->damage) {
		pRegion = DamageRegion(fPtr->damage);
		if (RegionNotEmpty(pRegion)) {
			BoxPtr ext = RegionExtents(pRegion);

			fugu_mark_screen_box(fPtr, ext->x1, ext->y1, ext->x2, ext->y2);
			DamageEmpty(fPtr->damage);
		}
	}

	if (!fPtr->screen_box_dirty)
		return;

	{
		int bx1 = fPtr->scr_x1, by1 = fPtr->scr_y1;
		int bx2 = fPtr->scr_x2, by2 = fPtr->scr_y2;

		fPtr->screen_box_dirty = FALSE;
		fugu_present_box(pScrn, bx1, by1, bx2, by2, TRUE);
	}
}

/*
 * Moorefield 64x64 ARGB8888 Hardware Cursor Callbacks
 */
static void
fugu_commit_hw_cursor_image(FuguPtr fPtr)
{
	__sync_synchronize();
	if (fPtr->cursor_visible && fPtr->kms_active) {
		(void)drmModeSetCursor(fPtr->drm_fd, fPtr->kms_crtc_id,
				       fPtr->cursor_handle,
				       FUGU_CURSOR_W, FUGU_CURSOR_H);
	}
}

static void
fugu_expand_mono_cursor(FuguPtr fPtr)
{
	const uint8_t *src_plane = fPtr->cursor_mono_bits;
	const uint8_t *msk_plane = fPtr->cursor_mono_bits + (FUGU_MONO_CURSOR_BYTES / 2U);
	uint32_t y, x;

	if (!fPtr->cursor_map)
		return;

	for (y = 0; y < FUGU_CURSOR_H; y++) {
		uint32_t *dst_row = fPtr->cursor_map + y * FUGU_CURSOR_W;
		const uint8_t *srow = src_plane + y * (FUGU_CURSOR_W / 8U);
		const uint8_t *mrow = msk_plane + y * (FUGU_CURSOR_W / 8U);

		for (x = 0; x < FUGU_CURSOR_W; x++) {
			uint8_t sbit = (srow[x >> 3] >> (x & 7U)) & 1U;
			uint8_t mbit = (mrow[x >> 3] >> (x & 7U)) & 1U;

			if (!mbit)
				dst_row[x] = 0x00000000U;
			else if (sbit)
				dst_row[x] = fPtr->cursor_fg;
			else
				dst_row[x] = fPtr->cursor_bg;
		}
	}

	fugu_commit_hw_cursor_image(fPtr);
}

static void
FuguCursorSetColors(ScrnInfoPtr pScrn, int bg, int fg)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);

	fPtr->cursor_bg = ((uint32_t)bg & 0x00FFFFFFU) | 0xFF000000U;
	fPtr->cursor_fg = ((uint32_t)fg & 0x00FFFFFFU) | 0xFF000000U;
	if (!fPtr->cursor_is_argb)
		fugu_expand_mono_cursor(fPtr);
}

static void
FuguCursorSetPosition(ScrnInfoPtr pScrn, int x, int y)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);

	fPtr->cursor_x = x;
	fPtr->cursor_y = y;
	if (fPtr->kms_active)
		(void)drmModeMoveCursor(fPtr->drm_fd, fPtr->kms_crtc_id, x, y);
}

static void
FuguCursorLoadImage(ScrnInfoPtr pScrn, unsigned char *bits)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);

	if (!bits)
		return;
	memcpy(fPtr->cursor_mono_bits, bits, FUGU_MONO_CURSOR_BYTES);
	fPtr->cursor_is_argb = FALSE;
	fugu_expand_mono_cursor(fPtr);
}

static void
FuguCursorHide(ScrnInfoPtr pScrn)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);

	fPtr->cursor_visible = FALSE;
	if (fPtr->kms_active)
		(void)drmModeSetCursor(fPtr->drm_fd, fPtr->kms_crtc_id, 0, 0, 0);
}

static void
FuguCursorShow(ScrnInfoPtr pScrn)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);

	fPtr->cursor_visible = TRUE;
	if (fPtr->kms_active && fPtr->cursor_handle) {
		(void)drmModeSetCursor(fPtr->drm_fd, fPtr->kms_crtc_id,
				       fPtr->cursor_handle,
				       FUGU_CURSOR_W, FUGU_CURSOR_H);
		(void)drmModeMoveCursor(fPtr->drm_fd, fPtr->kms_crtc_id,
					fPtr->cursor_x, fPtr->cursor_y);
	}
}

static Bool
FuguCursorUseHW(ScreenPtr pScreen, CursorPtr pCurs)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);

	if (!fPtr->kms_active || !fPtr->cursor_map || !pCurs || !pCurs->bits)
		return FALSE;
	return (pCurs->bits->width <= FUGU_CURSOR_W &&
		pCurs->bits->height <= FUGU_CURSOR_H);
}

static Bool
FuguCursorUseHWARGB(ScreenPtr pScreen, CursorPtr pCurs)
{
	return FuguCursorUseHW(pScreen, pCurs);
}

static void
FuguCursorLoadARGB(ScrnInfoPtr pScrn, CursorPtr pCurs)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);
	uint32_t w, h, y;

	if (!fPtr->cursor_map || !pCurs || !pCurs->bits || !pCurs->bits->argb)
		return;

	w = pCurs->bits->width;
	h = pCurs->bits->height;
	if (w > FUGU_CURSOR_W)
		w = FUGU_CURSOR_W;
	if (h > FUGU_CURSOR_H)
		h = FUGU_CURSOR_H;

	memset(fPtr->cursor_map, 0, FUGU_CURSOR_BYTES);
	for (y = 0; y < h; y++) {
		memcpy(fPtr->cursor_map + y * FUGU_CURSOR_W,
		       pCurs->bits->argb + y * pCurs->bits->width,
		       w * sizeof(uint32_t));
	}

	fPtr->cursor_is_argb = TRUE;
	fugu_commit_hw_cursor_image(fPtr);
}

static Bool
FuguInitHWCursor(ScreenPtr pScreen)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	xf86CursorInfoPtr info;

	if (!fPtr->kms_active || !fPtr->hw_cursor_opt || !fPtr->cursor_map)
		return FALSE;

	info = xf86CreateCursorInfoRec();
	if (!info)
		return FALSE;

	info->MaxWidth = FUGU_CURSOR_W;
	info->MaxHeight = FUGU_CURSOR_H;
	info->Flags = HARDWARE_CURSOR_SOURCE_MASK_NOT_INTERLEAVED |
		      HARDWARE_CURSOR_AND_SOURCE_WITH_MASK |
		      HARDWARE_CURSOR_TRUECOLOR_AT_8BPP |
		      HARDWARE_CURSOR_UPDATE_UNHIDDEN |
		      HARDWARE_CURSOR_ARGB;

	info->SetCursorColors = FuguCursorSetColors;
	info->SetCursorPosition = FuguCursorSetPosition;
	info->LoadCursorImage = FuguCursorLoadImage;
	info->HideCursor = FuguCursorHide;
	info->ShowCursor = FuguCursorShow;
	info->UseHWCursor = FuguCursorUseHW;
	info->UseHWCursorARGB = FuguCursorUseHWARGB;
	info->LoadCursorARGB = FuguCursorLoadARGB;

	if (!xf86InitCursor(pScreen, info)) {
		xf86DestroyCursorInfoRec(info);
		return FALSE;
	}

	fPtr->cursor_info = info;
	return TRUE;
}

/*
 * Atomic KMS Scanout + Hardware Cursor BO Initialization & Teardown
 */
static Bool
FuguInitKMS(ScrnInfoPtr pScrn)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);
	drmModeResPtr res;
	drmModeConnectorPtr conn = NULL;
	int i;

	if (drmSetMaster(fPtr->drm_fd) == 0)
		fPtr->drm_master = TRUE;

	res = drmModeGetResources(fPtr->drm_fd);
	if (!res)
		return FALSE;

	if (res->count_crtcs <= 0 || res->count_connectors <= 0) {
		drmModeFreeResources(res);
		return FALSE;
	}

	fPtr->kms_crtc_id = res->crtcs[0];
	for (i = 0; i < res->count_connectors; i++) {
		drmModeConnectorPtr c = drmModeGetConnector(fPtr->drm_fd,
							    res->connectors[i]);
		if (!c)
			continue;
		if (c->count_modes > 0 && c->connection == DRM_MODE_CONNECTED) {
			conn = c;
			break;
		}
		if (!conn && c->count_modes > 0)
			conn = c;
		else
			drmModeFreeConnector(c);
	}
	drmModeFreeResources(res);

	if (!conn)
		return FALSE;

	fPtr->kms_conn_id = conn->connector_id;
	fPtr->kms_mode = conn->modes[0];
	for (i = 0; i < conn->count_modes; i++) {
		if (conn->modes[i].hdisplay == pScrn->virtualX &&
		    conn->modes[i].vdisplay == pScrn->virtualY) {
			fPtr->kms_mode = conn->modes[i];
			break;
		}
	}
	drmModeFreeConnector(conn);

	fPtr->orig_crtc = drmModeGetCrtc(fPtr->drm_fd, fPtr->kms_crtc_id);
	fPtr->scanout_pitch = FUGU_ALIGN((uint32_t)pScrn->virtualX * 4U, 64U);

	for (i = 0; i < 2; i++) {
		struct drm_fugu_gem_create cr;
		struct drm_fugu_2d_op clr;
		struct drm_fugu_tla_submit sub;

		memset(&cr, 0, sizeof(cr));
		cr.size = (uint64_t)fPtr->scanout_pitch * (uint64_t)pScrn->virtualY;
		cr.flags = FUGU_GEM_FLAG_WC;
		if (ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_GEM_CREATE, &cr) < 0)
			goto err_kms;

		fPtr->scanout_handle[i] = cr.handle;
		fPtr->scanout_bo_size = cr.size;

		memset(&clr, 0, sizeof(clr));
		clr.op = FUGU_2D_OP_FILL;
		clr.fmt = FUGU_PIXFMT_ARGB8888;
		clr.dst_handle = cr.handle;
		clr.dst_stride = fPtr->scanout_pitch;
		clr.w = (uint32_t)pScrn->virtualX;
		clr.h = (uint32_t)pScrn->virtualY;
		clr.color = 0xFF000000U;

		memset(&sub, 0, sizeof(sub));
		sub.ops_ptr = (uint64_t)(uintptr_t)&clr;
		sub.num_ops = 1;
		(void)ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_TLA_SUBMIT, &sub);

		if (drmModeAddFB(fPtr->drm_fd,
				 (uint32_t)pScrn->virtualX,
				 (uint32_t)pScrn->virtualY,
				 24, 32, fPtr->scanout_pitch,
				 cr.handle, &fPtr->scanout_fb_id[i]) != 0)
			goto err_kms;
	}

	if (fPtr->hw_cursor_opt) {
		struct drm_fugu_gem_create ccr;

		memset(&ccr, 0, sizeof(ccr));
		ccr.size = FUGU_CURSOR_BYTES;
		ccr.flags = FUGU_GEM_FLAG_WC;
		if (ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_GEM_CREATE, &ccr) == 0) {
			void *cmap = mmap(NULL, ccr.size, PROT_READ | PROT_WRITE,
					  MAP_SHARED, fPtr->drm_fd,
					  (off_t)ccr.mmap_offset);
			if (cmap != MAP_FAILED) {
				fPtr->cursor_handle = ccr.handle;
				fPtr->cursor_bo_size = ccr.size;
				fPtr->cursor_map = (uint32_t *)cmap;
				memset(fPtr->cursor_map, 0, FUGU_CURSOR_BYTES);
			} else {
				struct drm_gem_close cl = { .handle = ccr.handle };

				(void)ioctl(fPtr->drm_fd, DRM_IOCTL_GEM_CLOSE, &cl);
			}
		}
	}

	fPtr->front_idx = 0;
	if (drmModeSetCrtc(fPtr->drm_fd, fPtr->kms_crtc_id,
			   fPtr->scanout_fb_id[0], 0, 0,
			   &fPtr->kms_conn_id, 1, &fPtr->kms_mode) != 0) {
		xf86DrvMsg(pScrn->scrnIndex, X_WARNING,
			   "drmModeSetCrtc failed (%s); falling back to FUGU_HANDLE_SCANOUT\n",
			   strerror(errno));
		goto err_kms;
	}

	fPtr->kms_active = TRUE;
	fPtr->prev_x1 = 0;
	fPtr->prev_y1 = 0;
	fPtr->prev_x2 = pScrn->virtualX;
	fPtr->prev_y2 = pScrn->virtualY;
	fPtr->prev_box_valid = TRUE;
	return TRUE;

err_kms:
	if (fPtr->cursor_map) {
		munmap(fPtr->cursor_map, fPtr->cursor_bo_size);
		fPtr->cursor_map = NULL;
	}
	if (fPtr->cursor_handle) {
		struct drm_gem_close cl = { .handle = fPtr->cursor_handle };

		(void)ioctl(fPtr->drm_fd, DRM_IOCTL_GEM_CLOSE, &cl);
		fPtr->cursor_handle = 0;
	}
	for (i = 0; i < 2; i++) {
		if (fPtr->scanout_fb_id[i]) {
			drmModeRmFB(fPtr->drm_fd, fPtr->scanout_fb_id[i]);
			fPtr->scanout_fb_id[i] = 0;
		}
		if (fPtr->scanout_handle[i]) {
			struct drm_gem_close cl = { .handle = fPtr->scanout_handle[i] };

			(void)ioctl(fPtr->drm_fd, DRM_IOCTL_GEM_CLOSE, &cl);
			fPtr->scanout_handle[i] = 0;
		}
	}
	if (fPtr->orig_crtc) {
		drmModeFreeCrtc(fPtr->orig_crtc);
		fPtr->orig_crtc = NULL;
	}
	fPtr->kms_active = FALSE;
	return FALSE;
}

static void
FuguRestoreKMS(FuguPtr fPtr)
{
	if (!fPtr->kms_active || fPtr->drm_fd < 0)
		return;

	(void)drmModeSetCursor(fPtr->drm_fd, fPtr->kms_crtc_id, 0, 0, 0);
	if (fPtr->orig_crtc && fPtr->orig_crtc->mode_valid &&
	    fPtr->orig_crtc->buffer_id) {
		(void)drmModeSetCrtc(fPtr->drm_fd,
				     fPtr->orig_crtc->crtc_id,
				     fPtr->orig_crtc->buffer_id,
				     fPtr->orig_crtc->x,
				     fPtr->orig_crtc->y,
				     &fPtr->kms_conn_id, 1,
				     &fPtr->orig_crtc->mode);
	}
}

/*
 * EXA 2D Hardware Acceleration Callbacks
 */
static Bool
FuguExaPrepareSolid(PixmapPtr pPixmap, int alu, Pixel planemask, Pixel fg)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pPixmap->drawable.pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	unsigned long off, pitch;

	if (pPixmap->drawable.bitsPerPixel != 32)
		return FALSE;
	if (!EXA_PM_IS_SOLID(&pPixmap->drawable, planemask))
		return FALSE;
	if (alu < 0 || alu > 15)
		return FALSE;

	off = exaGetPixmapOffset(pPixmap);
	pitch = exaGetPixmapPitch(pPixmap);
	if ((off & 63UL) || !pitch || (pitch & 3UL))
		return FALSE;

	fPtr->cur_dst_off = (uint32_t)off;
	fPtr->cur_dst_pitch = (uint32_t)pitch;
	fPtr->cur_fg = (uint32_t)fg;
	fPtr->cur_rop4 = fugu_rop4_solid[alu];
	return TRUE;
}

static void
FuguExaSolid(PixmapPtr pPixmap, int x1, int y1, int x2, int y2)
{
	ScreenPtr pScreen = pPixmap->drawable.pScreen;
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	struct drm_fugu_2d_op *op;

	if (x2 <= x1 || y2 <= y1)
		return;
	if (fPtr->batch_count >= FUGU_BATCH_CAP)
		fugu_flush_batch(fPtr);

	op = &fPtr->batch[fPtr->batch_count++];
	memset(op, 0, sizeof(*op));
	op->op = FUGU_2D_OP_FILL;
	op->fmt = FUGU_PIXFMT_ARGB8888;
	op->dst_handle = fPtr->vram_handle;
	op->dst_offset = fPtr->cur_dst_off;
	op->dst_stride = fPtr->cur_dst_pitch;
	op->dst_x = (uint32_t)x1;
	op->dst_y = (uint32_t)y1;
	op->w = (uint32_t)(x2 - x1);
	op->h = (uint32_t)(y2 - y1);
	op->color = fPtr->cur_fg;
	op->rop4 = (fPtr->cur_rop4 == 0xF0F0U) ? 0U : fPtr->cur_rop4;

	fugu_mark_gpu_dirty(fPtr,
			    (uint64_t)fPtr->cur_dst_off + (uint64_t)y1 * fPtr->cur_dst_pitch,
			    (uint64_t)(y2 - y1) * fPtr->cur_dst_pitch);
	if (fPtr->cur_dst_off == 0)
		fugu_mark_screen_box(fPtr, x1, y1, x2, y2);
	fPtr->stat_solid_ops++;
	exaMarkSync(pScreen);
}

static void
FuguExaDoneSolid(PixmapPtr pPixmap)
{
	(void)pPixmap;
}

static Bool
FuguExaPrepareCopy(PixmapPtr pSrcPixmap, PixmapPtr pDstPixmap,
		   int dx, int dy, int alu, Pixel planemask)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pDstPixmap->drawable.pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	unsigned long src_off, dst_off, src_pitch, dst_pitch;

	(void)dx;
	(void)dy;

	if (pSrcPixmap->drawable.bitsPerPixel != 32 ||
	    pDstPixmap->drawable.bitsPerPixel != 32)
		return FALSE;
	if (!EXA_PM_IS_SOLID(&pDstPixmap->drawable, planemask))
		return FALSE;
	if (alu < 0 || alu > 15)
		return FALSE;

	src_off = exaGetPixmapOffset(pSrcPixmap);
	dst_off = exaGetPixmapOffset(pDstPixmap);
	src_pitch = exaGetPixmapPitch(pSrcPixmap);
	dst_pitch = exaGetPixmapPitch(pDstPixmap);
	if ((src_off & 63UL) || (dst_off & 63UL) ||
	    !src_pitch || !dst_pitch || (src_pitch & 3UL) || (dst_pitch & 3UL))
		return FALSE;

	fPtr->cur_src_off = (uint32_t)src_off;
	fPtr->cur_src_pitch = (uint32_t)src_pitch;
	fPtr->cur_dst_off = (uint32_t)dst_off;
	fPtr->cur_dst_pitch = (uint32_t)dst_pitch;
	fPtr->cur_rop4 = fugu_rop4_copy[alu];
	return TRUE;
}

static void
FuguExaCopy(PixmapPtr pDstPixmap, int srcX, int srcY,
	    int dstX, int dstY, int width, int height)
{
	ScreenPtr pScreen = pDstPixmap->drawable.pScreen;
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	struct drm_fugu_2d_op *op;

	if (width <= 0 || height <= 0)
		return;
	if (fPtr->batch_count >= FUGU_BATCH_CAP)
		fugu_flush_batch(fPtr);

	op = &fPtr->batch[fPtr->batch_count++];
	memset(op, 0, sizeof(*op));
	op->op = FUGU_2D_OP_BLIT;
	op->fmt = FUGU_PIXFMT_ARGB8888;
	op->dst_handle = fPtr->vram_handle;
	op->src_handle = fPtr->vram_handle;
	op->dst_offset = fPtr->cur_dst_off;
	op->src_offset = fPtr->cur_src_off;
	op->dst_stride = fPtr->cur_dst_pitch;
	op->src_stride = fPtr->cur_src_pitch;
	op->src_x = (uint32_t)srcX;
	op->src_y = (uint32_t)srcY;
	op->dst_x = (uint32_t)dstX;
	op->dst_y = (uint32_t)dstY;
	op->w = (uint32_t)width;
	op->h = (uint32_t)height;
	op->rop4 = (fPtr->cur_rop4 == 0xCCCCU) ? 0U : fPtr->cur_rop4;

	fugu_mark_gpu_dirty(fPtr,
			    (uint64_t)fPtr->cur_dst_off + (uint64_t)dstY * fPtr->cur_dst_pitch,
			    (uint64_t)height * fPtr->cur_dst_pitch);
	if (fPtr->cur_dst_off == 0)
		fugu_mark_screen_box(fPtr, dstX, dstY, dstX + width, dstY + height);
	fPtr->stat_copy_ops++;
	exaMarkSync(pScreen);
}

static void
FuguExaDoneCopy(PixmapPtr pDstPixmap)
{
	(void)pDstPixmap;
}

static void
FuguExaWaitMarker(ScreenPtr pScreen, int marker)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);

	(void)marker;
	fugu_flush_batch(fPtr);
}

static Bool
FuguExaPrepareAccess(PixmapPtr pPix, int index)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pPix->drawable.pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	unsigned long off = exaGetPixmapOffset(pPix);
	unsigned long pitch = exaGetPixmapPitch(pPix);
	uint64_t sz = (uint64_t)pitch * pPix->drawable.height;

	(void)index;
	fugu_flush_batch(fPtr);
	if (sz > 0)
		fugu_sync_gpu_for_cpu(fPtr, off, sz);
	return TRUE;
}

static void
FuguExaFinishAccess(PixmapPtr pPix, int index)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pPix->drawable.pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);

	if (index == EXA_PREPARE_DEST || index == EXA_PREPARE_AUX_DEST) {
		unsigned long off = exaGetPixmapOffset(pPix);
		unsigned long pitch = exaGetPixmapPitch(pPix);
		uint64_t sz = (uint64_t)pitch * pPix->drawable.height;

		if (off == 0)
			fPtr->cpu_screen_dirty = TRUE;
		else
			fugu_mark_cpu_dirty(fPtr, off, sz);
	}
}

static Bool
FuguExaUploadToScreen(PixmapPtr pDst, int x, int y, int w, int h,
		      char *src, int src_pitch)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pDst->drawable.pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	int cpp = pDst->drawable.bitsPerPixel / 8;
	unsigned long dst_off, dst_pitch;
	uint8_t *dst_row;
	uint64_t span_off, span_len;
	int r;

	if (!cpp || w <= 0 || h <= 0)
		return FALSE;

	fugu_flush_batch(fPtr);

	dst_off = exaGetPixmapOffset(pDst);
	dst_pitch = exaGetPixmapPitch(pDst);
	span_off = dst_off + (uint64_t)y * dst_pitch;
	span_len = (uint64_t)h * dst_pitch;

	fugu_sync_gpu_for_cpu(fPtr, span_off, span_len);

	dst_row = fPtr->vram_map + span_off + (size_t)x * cpp;
	for (r = 0; r < h; r++) {
		memcpy(dst_row, src, (size_t)w * cpp);
		dst_row += dst_pitch;
		src += src_pitch;
	}

	fugu_cpu_sync_range(fPtr, span_off, span_len);
	if (dst_off == 0)
		fugu_mark_screen_box(fPtr, x, y, x + w, y + h);
	return TRUE;
}

static Bool
FuguExaDownloadFromScreen(PixmapPtr pSrc, int x, int y, int w, int h,
			  char *dst, int dst_pitch)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pSrc->drawable.pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	int cpp = pSrc->drawable.bitsPerPixel / 8;
	unsigned long src_off, src_pitch;
	const uint8_t *src_row;
	uint64_t span_off, span_len;
	int r;

	if (!cpp || w <= 0 || h <= 0)
		return FALSE;

	fugu_flush_batch(fPtr);

	src_off = exaGetPixmapOffset(pSrc);
	src_pitch = exaGetPixmapPitch(pSrc);
	span_off = src_off + (uint64_t)y * src_pitch;
	span_len = (uint64_t)h * src_pitch;

	fugu_sync_gpu_for_cpu(fPtr, span_off, span_len);

	src_row = fPtr->vram_map + span_off + (size_t)x * cpp;
	for (r = 0; r < h; r++) {
		memcpy(dst, src_row, (size_t)w * cpp);
		src_row += src_pitch;
		dst += dst_pitch;
	}
	return TRUE;
}

static Bool
FuguInitExa(ScreenPtr pScreen)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	ExaDriverPtr pExa;

	pExa = exaDriverAlloc();
	if (!pExa)
		return FALSE;

	pExa->exa_major = EXA_VERSION_MAJOR;
	pExa->exa_minor = EXA_VERSION_MINOR;
	pExa->memoryBase = fPtr->vram_map;
	pExa->offScreenBase = FUGU_ALIGN(fPtr->line_length * pScrn->virtualY, 64U);
	pExa->memorySize = fPtr->vram_size;
	pExa->flags = EXA_OFFSCREEN_PIXMAPS |
		      EXA_SUPPORTS_OFFSCREEN_OVERLAPS |
		      EXA_SUPPORTS_PREPARE_AUX;
	pExa->pixmapOffsetAlign = 64;
	pExa->pixmapPitchAlign = 64;
	pExa->maxX = 8192;
	pExa->maxY = 8192;

	pExa->PrepareSolid = FuguExaPrepareSolid;
	pExa->Solid = FuguExaSolid;
	pExa->DoneSolid = FuguExaDoneSolid;

	pExa->PrepareCopy = FuguExaPrepareCopy;
	pExa->Copy = FuguExaCopy;
	pExa->DoneCopy = FuguExaDoneCopy;

	pExa->UploadToScreen = FuguExaUploadToScreen;
	pExa->DownloadFromScreen = FuguExaDownloadFromScreen;
	pExa->WaitMarker = FuguExaWaitMarker;
	pExa->PrepareAccess = FuguExaPrepareAccess;
	pExa->FinishAccess = FuguExaFinishAccess;

	if (!exaDriverInit(pScreen, pExa)) {
		free(pExa);
		return FALSE;
	}

	fPtr->pExa = pExa;
	xf86DrvMsg(pScrn->scrnIndex, X_INFO,
		   "EXA 2D initialized: %lu KiB total GEM VRAM (%lu KiB offscreen pixmaps)\n",
		   (unsigned long)(pExa->memorySize / 1024),
		   (unsigned long)((pExa->memorySize - pExa->offScreenBase) / 1024));
	return TRUE;
}

/*
 * Screen Resource, Damage BlockHandler, VT Switch & Teardown Hooks
 */
static void
FuguBlockHandler(ScreenPtr pScreen, void *timeout)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);

	pScreen->BlockHandler = fPtr->BlockHandler;
	(*pScreen->BlockHandler)(pScreen, timeout);
	fPtr->BlockHandler = pScreen->BlockHandler;
	pScreen->BlockHandler = FuguBlockHandler;

	if (!fPtr->root_damage_registered && pScreen->root && fPtr->damage) {
		DamageUnregister(fPtr->damage);
		DamageRegister(&pScreen->root->drawable, fPtr->damage);
		fPtr->root_damage_registered = TRUE;
		fugu_mark_screen_box(fPtr, 0, 0, pScrn->virtualX, pScrn->virtualY);
	}

	fugu_present_damage(pScrn);
}

static Bool
FuguCreateScreenResources(ScreenPtr pScreen)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	PixmapPtr pPixmap;
	Bool ret;

	pScreen->CreateScreenResources = fPtr->CreateScreenResources;
	ret = (*pScreen->CreateScreenResources)(pScreen);
	fPtr->CreateScreenResources = pScreen->CreateScreenResources;
	pScreen->CreateScreenResources = FuguCreateScreenResources;
	if (!ret)
		return FALSE;

	pPixmap = pScreen->GetScreenPixmap(pScreen);
	fPtr->damage = DamageCreate(NULL, NULL, DamageReportNone, TRUE,
				    pScreen, pPixmap);
	if (!fPtr->damage)
		return FALSE;

	DamageRegister(&pPixmap->drawable, fPtr->damage);
	fugu_present_box(pScrn, 0, 0, pScrn->virtualX, pScrn->virtualY, TRUE);
	return TRUE;
}

static Bool
FuguEnterVT(ScrnInfoPtr pScrn)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);

	if (fPtr->used_fbdevhw && !fbdevHWEnterVT(pScrn))
		return FALSE;

	pScrn->vtSema = TRUE;
	if (fPtr->kms_active) {
		if (drmSetMaster(fPtr->drm_fd) == 0)
			fPtr->drm_master = TRUE;
		(void)drmModeSetCrtc(fPtr->drm_fd, fPtr->kms_crtc_id,
				     fPtr->scanout_fb_id[fPtr->front_idx], 0, 0,
				     &fPtr->kms_conn_id, 1, &fPtr->kms_mode);
		fPtr->prev_x1 = 0;
		fPtr->prev_y1 = 0;
		fPtr->prev_x2 = pScrn->virtualX;
		fPtr->prev_y2 = pScrn->virtualY;
		fPtr->prev_box_valid = TRUE;
		if (fPtr->cursor_visible && fPtr->cursor_handle)
			FuguCursorShow(pScrn);
	}

	fugu_present_box(pScrn, 0, 0, pScrn->virtualX, pScrn->virtualY, TRUE);
	return TRUE;
}

static void
FuguLeaveVT(ScrnInfoPtr pScrn)
{
	FuguPtr fPtr = FUGU_PTR(pScrn);

	fugu_flush_batch(fPtr);
	if (fPtr->kms_active) {
		FuguRestoreKMS(fPtr);
		if (fPtr->drm_master) {
			(void)drmDropMaster(fPtr->drm_fd);
			fPtr->drm_master = FALSE;
		}
	}
	if (fPtr->used_fbdevhw)
		fbdevHWLeaveVT(pScrn);
	pScrn->vtSema = FALSE;
}

static Bool
FuguCloseScreen(ScreenPtr pScreen)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	int i;

	fugu_flush_batch(fPtr);

	if (fPtr->damage) {
		DamageUnregister(fPtr->damage);
		DamageDestroy(fPtr->damage);
		fPtr->damage = NULL;
	}

	if (fPtr->cursor_info) {
		xf86DestroyCursorInfoRec(fPtr->cursor_info);
		fPtr->cursor_info = NULL;
	}

	if (fPtr->pExa) {
		exaDriverFini(pScreen);
		free(fPtr->pExa);
		fPtr->pExa = NULL;
	}

	if (pScrn->vtSema) {
		if (fPtr->kms_active)
			FuguRestoreKMS(fPtr);
		if (fPtr->used_fbdevhw)
			fbdevHWRestore(pScrn);
	}

	if (fPtr->cursor_map) {
		munmap(fPtr->cursor_map, fPtr->cursor_bo_size);
		fPtr->cursor_map = NULL;
	}
	if (fPtr->cursor_handle && fPtr->drm_fd >= 0) {
		struct drm_gem_close cl = { .handle = fPtr->cursor_handle };

		(void)ioctl(fPtr->drm_fd, DRM_IOCTL_GEM_CLOSE, &cl);
		fPtr->cursor_handle = 0;
	}

	for (i = 0; i < 2; i++) {
		if (fPtr->scanout_fb_id[i] && fPtr->drm_fd >= 0) {
			drmModeRmFB(fPtr->drm_fd, fPtr->scanout_fb_id[i]);
			fPtr->scanout_fb_id[i] = 0;
		}
		if (fPtr->scanout_handle[i] && fPtr->drm_fd >= 0) {
			struct drm_gem_close cl = { .handle = fPtr->scanout_handle[i] };

			(void)ioctl(fPtr->drm_fd, DRM_IOCTL_GEM_CLOSE, &cl);
			fPtr->scanout_handle[i] = 0;
		}
	}

	if (fPtr->orig_crtc) {
		drmModeFreeCrtc(fPtr->orig_crtc);
		fPtr->orig_crtc = NULL;
	}

	if (fPtr->drm_master && fPtr->drm_fd >= 0) {
		(void)drmDropMaster(fPtr->drm_fd);
		fPtr->drm_master = FALSE;
	}

	if (fPtr->vram_map && fPtr->vram_map != MAP_FAILED) {
		munmap(fPtr->vram_map, fPtr->vram_size);
		fPtr->vram_map = NULL;
	}
	if (fPtr->vram_handle && fPtr->drm_fd >= 0) {
		struct drm_gem_close cl = { .handle = fPtr->vram_handle };

		(void)ioctl(fPtr->drm_fd, DRM_IOCTL_GEM_CLOSE, &cl);
		fPtr->vram_handle = 0;
	}
	if (fPtr->drm_fd >= 0) {
		close(fPtr->drm_fd);
		fPtr->drm_fd = -1;
	}

	xf86DrvMsg(pScrn->scrnIndex, X_INFO,
		   "Session totals: solid_ops=%llu copy_ops=%llu scanout_blits=%llu page_flips=%llu\n",
		   (unsigned long long)fPtr->stat_solid_ops,
		   (unsigned long long)fPtr->stat_copy_ops,
		   (unsigned long long)fPtr->stat_scanout_blits,
		   (unsigned long long)fPtr->stat_page_flips);

	pScrn->vtSema = FALSE;
	pScreen->CreateScreenResources = fPtr->CreateScreenResources;
	pScreen->BlockHandler = fPtr->BlockHandler;
	pScreen->CloseScreen = fPtr->CloseScreen;
	return (*pScreen->CloseScreen)(pScreen);
}

static void
FuguLoadPalette(ScrnInfoPtr pScrn, int numColors, int *indices,
		LOCO *colors, VisualPtr pVisual)
{
	(void)pScrn;
	(void)numColors;
	(void)indices;
	(void)colors;
	(void)pVisual;
}

static Bool
FuguSaveScreen(ScreenPtr pScreen, int mode)
{
	(void)pScreen;
	(void)mode;
	return TRUE;
}

static void
FuguDPMSSet(ScrnInfoPtr pScrn, int mode, int flags)
{
	(void)pScrn;
	(void)mode;
	(void)flags;
}

static Bool
FuguSwitchMode(ScrnInfoPtr pScrn, DisplayModePtr mode)
{
	(void)pScrn;
	(void)mode;
	return TRUE;
}

static void
FuguAdjustFrame(ScrnInfoPtr pScrn, int x, int y)
{
	(void)pScrn;
	(void)x;
	(void)y;
}

static ModeStatus
FuguValidMode(ScrnInfoPtr pScrn, DisplayModePtr mode, Bool verbose, int flags)
{
	(void)pScrn;
	(void)mode;
	(void)verbose;
	(void)flags;
	return MODE_OK;
}

static int
fugu_open_drm_device(const char *preferred)
{
	const char *candidates[4];
	int n = 0, i;

	if (preferred && *preferred)
		candidates[n++] = preferred;
	candidates[n++] = "/dev/dri/card0";
	candidates[n++] = "/dev/dri/card1";
	candidates[n++] = "/dev/dri/renderD128";

	for (i = 0; i < n; i++) {
		struct drm_fugu_get_info info;
		int fd = open(candidates[i], O_RDWR | O_CLOEXEC);

		if (fd < 0)
			continue;
		memset(&info, 0, sizeof(info));
		if (ioctl(fd, DRM_IOCTL_FUGU_GET_INFO, &info) == 0)
			return fd;
		close(fd);
	}
	return -1;
}

static Bool
FuguScreenInit(ScreenPtr pScreen, int argc, char **argv)
{
	ScrnInfoPtr pScrn = xf86ScreenToScrn(pScreen);
	FuguPtr fPtr = FUGU_PTR(pScrn);
	const char *render_dev;
	struct drm_fugu_gem_create cr;
	VisualPtr visual;
	Bool hw_cursor_active = FALSE;
	int init_picture = 0;

	(void)argc;
	(void)argv;

	render_dev = xf86GetOptValString(fPtr->Options, OPT_RENDERDEV);
	fPtr->drm_fd = fugu_open_drm_device(render_dev);
	if (fPtr->drm_fd < 0) {
		xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
			   "Failed to open fugu_rgx DRM device (%s) - is fugu_rgx_drm.ko loaded?\n",
			   render_dev ? render_dev : "/dev/dri/card0");
		return FALSE;
	}

	if (ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_GET_INFO, &fPtr->hw_info) < 0) {
		xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
			   "DRM_IOCTL_FUGU_GET_INFO failed (%s)\n", strerror(errno));
		close(fPtr->drm_fd);
		fPtr->drm_fd = -1;
		return FALSE;
	}

	memset(&cr, 0, sizeof(cr));
	cr.size = FUGU_VRAM_POOL_BYTES;
	cr.flags = 0; /* WB-cached GEM BO for fast CPU fallbacks + hardware TLA */
	if (ioctl(fPtr->drm_fd, DRM_IOCTL_FUGU_GEM_CREATE, &cr) < 0) {
		xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
			   "Failed to allocate 32 MiB GEM VRAM pool (%s)\n",
			   strerror(errno));
		close(fPtr->drm_fd);
		fPtr->drm_fd = -1;
		return FALSE;
	}

	fPtr->vram_map = mmap(NULL, cr.size, PROT_READ | PROT_WRITE, MAP_SHARED,
			      fPtr->drm_fd, (off_t)cr.mmap_offset);
	if (fPtr->vram_map == MAP_FAILED) {
		xf86DrvMsg(pScrn->scrnIndex, X_ERROR, "mmap(GEM VRAM) failed\n");
		close(fPtr->drm_fd);
		fPtr->drm_fd = -1;
		return FALSE;
	}
	fPtr->vram_handle = cr.handle;
	fPtr->vram_size = cr.size;
	if (fPtr->used_fbdevhw)
		fPtr->line_length = (uint32_t)fbdevHWGetLineLength(pScrn);
	else
		fPtr->line_length = FUGU_ALIGN((uint32_t)pScrn->virtualX * 4U, 64U);

	xf86DrvMsg(pScrn->scrnIndex, X_INFO,
		   "PowerVR G6430 TLA active (CORE=0x%08x_%08x REV=0x%08x pipe=%u VSync=%s)\n",
		   fPtr->hw_info.hw_core_id_hi, fPtr->hw_info.hw_core_id_lo,
		   fPtr->hw_info.hw_core_rev, fPtr->hw_info.active_vdc_pipe,
		   fPtr->vsync ? "on" : "off");

	pScrn->vtSema = TRUE;
	if (fPtr->used_fbdevhw) {
		fbdevHWSave(pScrn);
		if (!fbdevHWModeInit(pScrn, pScrn->currentMode))
			return FALSE;
		fbdevHWSaveScreen(pScreen, SCREEN_SAVER_ON);
		fbdevHWAdjustFrame(pScrn, 0, 0);
	}

	/*
	 * Acquire Atomic KMS CRTC + double-buffered PSB_GTT scanout BOs so
	 * our KMS primary plane owns DSPBSURF cleanly.
	 */
	(void)FuguInitKMS(pScrn);

	miClearVisualTypes();
	if (!miSetVisualTypes(pScrn->depth, TrueColorMask,
			      pScrn->rgbBits, TrueColor))
		return FALSE;
	if (!miSetPixmapDepths())
		return FALSE;

	pScrn->displayWidth = (int)(fPtr->line_length / (pScrn->bitsPerPixel / 8));
	if (pScrn->bitsPerPixel == 32 || pScrn->bitsPerPixel == 16)
		init_picture = 1;

	if (!fbScreenInit(pScreen, fPtr->vram_map, pScrn->virtualX,
			  pScrn->virtualY, pScrn->xDpi, pScrn->yDpi,
			  pScrn->displayWidth, pScrn->bitsPerPixel))
		return FALSE;

	if (pScrn->bitsPerPixel > 8) {
		visual = pScreen->visuals + pScreen->numVisuals;
		while (--visual >= pScreen->visuals) {
			if ((visual->class | DynamicClass) == DirectColor) {
				visual->offsetRed = pScrn->offset.red;
				visual->offsetGreen = pScrn->offset.green;
				visual->offsetBlue = pScrn->offset.blue;
				visual->redMask = pScrn->mask.red;
				visual->greenMask = pScrn->mask.green;
				visual->blueMask = pScrn->mask.blue;
			}
		}
	}

	if (init_picture && !fbPictureInit(pScreen, NULL, 0))
		xf86DrvMsg(pScrn->scrnIndex, X_WARNING, "fbPictureInit failed\n");

	if (!FuguInitExa(pScreen)) {
		xf86DrvMsg(pScrn->scrnIndex, X_ERROR, "FuguInitExa failed\n");
		return FALSE;
	}

	if (!DamageSetup(pScreen))
		return FALSE;

	xf86SetBlackWhitePixels(pScreen);
	xf86SetBackingStore(pScreen);
	xf86SetSilkenMouse(pScreen);
	miDCInitialize(pScreen, xf86GetPointerScreenFuncs());

	hw_cursor_active = FuguInitHWCursor(pScreen);
	if (fPtr->kms_active) {
		xf86DrvMsg(pScrn->scrnIndex, X_INFO,
			   "Atomic KMS PSB_GTT double-buffered page-flip active (CRTC=%u FB=%u/%u HWCursor=%s)\n",
			   fPtr->kms_crtc_id, fPtr->scanout_fb_id[0],
			   fPtr->scanout_fb_id[1],
			   hw_cursor_active ? "64x64 ARGB8888" : "software");
	}

	if (!miCreateDefColormap(pScreen))
		return FALSE;

	if (!xf86HandleColormaps(pScreen, 256, 8, FuguLoadPalette,
				 NULL, CMAP_PALETTED_TRUECOLOR))
		return FALSE;

	if (fPtr->used_fbdevhw) {
		xf86DPMSInit(pScreen, fbdevHWDPMSSetWeak(), 0);
		pScreen->SaveScreen = fbdevHWSaveScreenWeak();
	} else {
		xf86DPMSInit(pScreen, FuguDPMSSet, 0);
		pScreen->SaveScreen = FuguSaveScreen;
	}

	fPtr->CreateScreenResources = pScreen->CreateScreenResources;
	pScreen->CreateScreenResources = FuguCreateScreenResources;

	fPtr->BlockHandler = pScreen->BlockHandler;
	pScreen->BlockHandler = FuguBlockHandler;

	fPtr->CloseScreen = pScreen->CloseScreen;
	pScreen->CloseScreen = FuguCloseScreen;

	return TRUE;
}

static Bool
FuguPreInit(ScrnInfoPtr pScrn, int flags)
{
	FuguPtr fPtr;
	rgb zeros = { 0.0f, 0.0f, 0.0f };
	Gamma gzeros = { 0.0f, 0.0f, 0.0f };
	uint32_t width = 1920, height = 1080;
	int probe_fd;

	if (flags & PROBE_DETECT)
		return FALSE;
	if (pScrn->numEntities != 1)
		return FALSE;

	pScrn->monitor = pScrn->confScreen->monitor;
	if (!pScrn->driverPrivate)
		pScrn->driverPrivate = xnfcalloc(1, sizeof(FuguRec));
	fPtr = FUGU_PTR(pScrn);
	fPtr->drm_fd = -1;
	fPtr->cursor_fg = 0xFFFFFFFFU;
	fPtr->cursor_bg = 0xFF000000U;
	fPtr->pEnt = xf86GetEntityInfo(pScrn->entityList[0]);

	pScrn->progClock = TRUE;
	pScrn->rgbBits = 8;
	pScrn->chipset = "PowerVR G6430 (open-rogue-fw)";

	if (fPtr->used_fbdevhw) {
		const char *fbdev_path;
		int default_depth, fbbpp;

		if (!xf86LoadSubModule(pScrn, "fbdevhw"))
			return FALSE;
		fbdev_path = xf86FindOptionValue(fPtr->pEnt->device->options, "fbdev");
		if (!fbdevHWInit(pScrn, NULL, (char *)fbdev_path))
			return FALSE;
		default_depth = fbdevHWGetDepth(pScrn, &fbbpp);
		if (!xf86SetDepthBpp(pScrn, default_depth, default_depth, fbbpp,
				     Support24bppFb | Support32bppFb))
			return FALSE;
		pScrn->videoRam = fbdevHWGetVidmem(pScrn);
	} else {
		if (!xf86SetDepthBpp(pScrn, 24, 24, 32, Support32bppFb))
			return FALSE;
		pScrn->videoRam = FUGU_VRAM_POOL_BYTES / 1024;
	}
	xf86PrintDepthBpp(pScrn);

	if (pScrn->bitsPerPixel != 32) {
		xf86DrvMsg(pScrn->scrnIndex, X_ERROR,
			   "Fugu EXA requires a 32bpp scanout framebuffer (got %d)\n",
			   pScrn->bitsPerPixel);
		return FALSE;
	}

	if (!xf86SetWeight(pScrn, zeros, zeros))
		return FALSE;
	if (!xf86SetDefaultVisual(pScrn, -1))
		return FALSE;
	if (!xf86SetGamma(pScrn, gzeros))
		return FALSE;

	xf86CollectOptions(pScrn, NULL);
	fPtr->Options = malloc(sizeof(FuguOptions));
	if (!fPtr->Options)
		return FALSE;
	memcpy(fPtr->Options, FuguOptions, sizeof(FuguOptions));
	xf86ProcessOptions(pScrn->scrnIndex, pScrn->options, fPtr->Options);

	fPtr->hw_cursor_opt = xf86ReturnOptValBool(fPtr->Options, OPT_HWCURSOR, TRUE);
	fPtr->vsync = xf86ReturnOptValBool(fPtr->Options, OPT_VSYNC, TRUE);
	fPtr->debug_stats = xf86ReturnOptValBool(fPtr->Options, OPT_DEBUG_STATS, FALSE);

	if (fPtr->used_fbdevhw) {
		fbdevHWUseBuildinMode(pScrn);
		pScrn->currentMode = pScrn->modes;
		pScrn->displayWidth = fbdevHWGetLineLength(pScrn) / (pScrn->bitsPerPixel / 8);
	} else {
		DisplayModePtr mode;
		const char *rdev = xf86GetOptValString(fPtr->Options, OPT_RENDERDEV);

		probe_fd = fugu_open_drm_device(rdev);
		if (probe_fd >= 0) {
			struct drm_fugu_get_info inf;

			memset(&inf, 0, sizeof(inf));
			if (ioctl(probe_fd, DRM_IOCTL_FUGU_GET_INFO, &inf) == 0 &&
			    inf.scanout_width >= 320 && inf.scanout_height >= 200) {
				width = inf.scanout_width;
				height = inf.scanout_height;
			}
			close(probe_fd);
		}

		mode = xnfcalloc(1, sizeof(DisplayModeRec));
		mode->name = xnfstrdup("1920x1080");
		mode->status = MODE_OK;
		mode->type = M_T_BUILTIN | M_T_PREFERRED;
		mode->Clock = 148500;
		mode->HDisplay = (int)width;
		mode->HSyncStart = (int)width + 88;
		mode->HSyncEnd = (int)width + 132;
		mode->HTotal = (int)width + 280;
		mode->VDisplay = (int)height;
		mode->VSyncStart = (int)height + 4;
		mode->VSyncEnd = (int)height + 9;
		mode->VTotal = (int)height + 45;
		mode->VRefresh = 60.0f;
		mode->next = mode;
		mode->prev = mode;

		pScrn->modes = mode;
		pScrn->currentMode = mode;
		pScrn->virtualX = (int)width;
		pScrn->virtualY = (int)height;
		pScrn->displayWidth = (int)(FUGU_ALIGN(width * 4U, 64U) / 4U);
	}

	xf86PrintModes(pScrn);
	xf86SetDpi(pScrn, 0, 0);

	if (!xf86LoadSubModule(pScrn, "fb"))
		return FALSE;
	if (!xf86LoadSubModule(pScrn, "exa"))
		return FALSE;
	(void)xf86LoadSubModule(pScrn, "ramdac");

	return TRUE;
}

static const OptionInfoRec *
FuguAvailableOptions(int chipid, int bustype)
{
	(void)chipid;
	(void)bustype;
	return FuguOptions;
}

static void
FuguIdentify(int flags)
{
	(void)flags;
	xf86Msg(X_INFO, "FUGU: Open-Source PowerVR G6430 Atomic KMS + 2D EXA Driver (open-rogue-fw)\n");
}

static Bool
FuguDriverFunc(ScrnInfoPtr pScrn, xorgDriverFuncOp op, void *ptr)
{
	xorgHWFlags *flag;

	(void)pScrn;
	switch (op) {
	case GET_REQUIRED_HW_INTERFACES:
		flag = (CARD32 *)ptr;
		*flag = 0;
		return TRUE;
	default:
		return FALSE;
	}
}

static void
fugu_setup_scrn_hooks(ScrnInfoPtr pScrn, Bool use_fbdevhw)
{
	FuguPtr fPtr;

	if (!pScrn->driverPrivate)
		pScrn->driverPrivate = xnfcalloc(1, sizeof(FuguRec));
	fPtr = FUGU_PTR(pScrn);
	fPtr->used_fbdevhw = use_fbdevhw;

	pScrn->driverVersion = FUGU_DRIVER_VERSION;
	pScrn->driverName = FUGU_DRIVER_NAME;
	pScrn->name = "FUGU";
	pScrn->PreInit = FuguPreInit;
	pScrn->ScreenInit = FuguScreenInit;
	pScrn->EnterVT = FuguEnterVT;
	pScrn->LeaveVT = FuguLeaveVT;

	if (use_fbdevhw) {
		pScrn->SwitchMode = fbdevHWSwitchModeWeak();
		pScrn->AdjustFrame = fbdevHWAdjustFrameWeak();
		pScrn->ValidMode = fbdevHWValidModeWeak();
	} else {
		pScrn->SwitchMode = FuguSwitchMode;
		pScrn->AdjustFrame = FuguAdjustFrame;
		pScrn->ValidMode = FuguValidMode;
	}
}

/* Intel Moorefield (Atom Z3560/Z3580) + PowerVR G6430 PCI ID 8086:1480 */
static const struct pci_id_match FuguPciMatch[] = {
	{ 0x8086, 0x1480, PCI_MATCH_ANY, PCI_MATCH_ANY, 0, 0, 0 },
	{ 0, 0, 0, 0, 0, 0, 0 }
};

static Bool
FuguPciProbe(DriverPtr drv, int entity_num, struct pci_device *dev,
	     intptr_t match_data)
{
	ScrnInfoPtr pScrn;

	(void)drv;
	(void)dev;
	(void)match_data;
	pScrn = xf86ConfigPciEntity(NULL, 0, entity_num, NULL,
				    NULL, NULL, NULL, NULL, NULL);
	if (!pScrn)
		return FALSE;
	fugu_setup_scrn_hooks(pScrn, FALSE);
	return TRUE;
}

#ifdef XSERVER_PLATFORM_BUS
static Bool
FuguPlatformProbe(DriverPtr drv, int entity_num, int flags,
		  struct xf86_platform_device *dev, intptr_t match_data)
{
	ScrnInfoPtr pScrn;

	(void)dev;
	(void)match_data;
	if (flags & PLATFORM_PROBE_GPU_SCREEN)
		return FALSE;

	pScrn = xf86AllocateScreen(drv, 0);
	if (!pScrn)
		return FALSE;

	if (xf86IsEntitySharable(entity_num))
		xf86SetEntityShared(entity_num);
	xf86AddEntityToScreen(pScrn, entity_num);
	fugu_setup_scrn_hooks(pScrn, FALSE);
	return TRUE;
}
#endif

static Bool
FuguProbe(DriverPtr drv, int flags)
{
	GDevPtr *devSections;
	int i, numDevSections, entity;
	Bool foundScreen = FALSE;

	if (flags & PROBE_DETECT)
		return FALSE;

	numDevSections = xf86MatchDevice(FUGU_DRIVER_NAME, &devSections);
	if (numDevSections <= 0)
		return FALSE;

	if (!xf86LoadDrvSubModule(drv, "fbdevhw")) {
		free(devSections);
		return FALSE;
	}

	for (i = 0; i < numDevSections; i++) {
		const char *dev = xf86FindOptionValue(devSections[i]->options, "fbdev");

		if (fbdevHWProbe(NULL, (char *)dev, NULL)) {
			ScrnInfoPtr pScrn;

			entity = xf86ClaimFbSlot(drv, 0, devSections[i], TRUE);
			pScrn = xf86ConfigFbEntity(NULL, 0, entity,
						   NULL, NULL, NULL, NULL);
			if (pScrn) {
				foundScreen = TRUE;
				pScrn->Probe = FuguProbe;
				fugu_setup_scrn_hooks(pScrn, TRUE);
			}
		}
	}

	free(devSections);
	return foundScreen;
}

_X_EXPORT DriverRec FUGU = {
	FUGU_DRIVER_VERSION,
	FUGU_DRIVER_NAME,
	FuguIdentify,
	FuguProbe,
	FuguAvailableOptions,
	NULL,
	0,
	FuguDriverFunc,
	FuguPciMatch,
	FuguPciProbe,
#ifdef XSERVER_PLATFORM_BUS
	FuguPlatformProbe,
#else
	NULL,
#endif
};

static XF86ModuleVersionInfo FuguVersRec = {
	FUGU_MODULE_NAME,
	MODULEVENDORSTRING,
	MODINFOSTRING1,
	MODINFOSTRING2,
	XORG_VERSION_CURRENT,
	1, 1, 0,
	ABI_CLASS_VIDEODRV,
	ABI_VIDEODRV_VERSION,
	MOD_CLASS_VIDEODRV,
	{ 0, 0, 0, 0 }
};

static void *
FuguSetup(void *module, void *opts, int *errmaj, int *errmin)
{
	static Bool setupDone = FALSE;

	(void)opts;
	(void)errmin;
	if (!setupDone) {
		setupDone = TRUE;
		xf86AddDriver(&FUGU, module, HaveDriverFuncs);
		return (void *)1;
	}
	if (errmaj)
		*errmaj = LDR_ONCEONLY;
	return NULL;
}

_X_EXPORT XF86ModuleData fuguModuleData = {
	&FuguVersRec,
	FuguSetup,
	NULL
};
