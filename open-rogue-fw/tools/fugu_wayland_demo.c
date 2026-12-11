// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_wayland_demo.c - Native Wayland (xdg-shell + PRIME GEM) Hardware 2D
 * Showcase for ASUS/Google Nexus Player (PowerVR G6430 + open-rogue-fw).
 *
 * Architecture:
 *   - Pure Wayland client (wl_compositor + xdg_wm_base + xdg-decoration +
 *     wl_surface_frame 60 Hz callback) — zero X11 / Xwayland dependency.
 *   - Allocates double-buffered GPU GEM BOs via /dev/dri/renderD128, exports
 *     them as zero-copy PRIME dma-buf fds (drmPrimeHandleToFD), and binds them
 *     directly as Wayland wl_shm_pool buffers (WL_SHM_FORMAT_XRGB8888).
 *   - Renders every pixel in hardware on the PowerVR G6430 2D TLA engine
 *     (batched FUGU_2D_OP_FILL, offscreen sprite/glyph FUGU_2D_OP_BLIT,
 *     hardware ROP4 GXxor 0x5A5A prisms, and overlap-safe self-copy marquee)
 *     directly into the Wayland wl_buffer with zero CPU rendering/copying.
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <linux/uinput.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"

#include <drm/drm.h>
#include <xf86drm.h>
#include "fugu_rgx_drm.h"

#define WIN_W       1120
#define WIN_H       880
#define WIN_STRIDE  (((WIN_W * 4) + 63) & ~63)
#define MARQUEE_H   48
#define NUM_SPRITES 28
#define NUM_STARS   90
#define MAX_OPS     768

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig)
{
	(void)sig;
	g_stop = 1;
}

/* Compact 8x8 ASCII font covering 0x20..0x5F */
static const uint8_t font8x8[64][8] = {
	{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
	{0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, /* '!' */
	{0x66,0x66,0x24,0x00,0x00,0x00,0x00,0x00}, /* '"' */
	{0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, /* '#' */
	{0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, /* '$' */
	{0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, /* '%' */
	{0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, /* '&' */
	{0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, /* ''' */
	{0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* '(' */
	{0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* ')' */
	{0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* '*' */
	{0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* '+' */
	{0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* ',' */
	{0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* '-' */
	{0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* '.' */
	{0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, /* '/' */
	{0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}, /* '0' */
	{0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}, /* '1' */
	{0x3C,0x66,0x06,0x1C,0x30,0x66,0x7E,0x00}, /* '2' */
	{0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}, /* '3' */
	{0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x1E,0x00}, /* '4' */
	{0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}, /* '5' */
	{0x1C,0x30,0x60,0x7C,0x66,0x66,0x3C,0x00}, /* '6' */
	{0x7E,0x66,0x06,0x0C,0x18,0x18,0x18,0x00}, /* '7' */
	{0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}, /* '8' */
	{0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}, /* '9' */
	{0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, /* ':' */
	{0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}, /* ';' */
	{0x0E,0x18,0x30,0x60,0x30,0x18,0x0E,0x00}, /* '<' */
	{0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, /* '=' */
	{0x70,0x18,0x0C,0x06,0x0C,0x18,0x70,0x00}, /* '>' */
	{0x3C,0x66,0x06,0x0C,0x18,0x00,0x18,0x00}, /* '?' */
	{0x3E,0x63,0x6F,0x69,0x6F,0x60,0x3E,0x00}, /* '@' */
	{0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}, /* 'A' */
	{0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}, /* 'B' */
	{0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}, /* 'C' */
	{0x78,0x6C,0x66,0x66,0x66,0x6C,0x78,0x00}, /* 'D' */
	{0x7E,0x60,0x60,0x78,0x60,0x60,0x7E,0x00}, /* 'E' */
	{0x7E,0x60,0x60,0x78,0x60,0x60,0x60,0x00}, /* 'F' */
	{0x3C,0x66,0x60,0x6E,0x66,0x66,0x3E,0x00}, /* 'G' */
	{0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}, /* 'H' */
	{0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 'I' */
	{0x1E,0x0C,0x0C,0x0C,0x6C,0x6C,0x38,0x00}, /* 'J' */
	{0x66,0x6C,0x78,0x70,0x78,0x6C,0x66,0x00}, /* 'K' */
	{0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}, /* 'L' */
	{0xC6,0xEE,0xFE,0xD6,0xC6,0xC6,0xC6,0x00}, /* 'M' */
	{0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}, /* 'N' */
	{0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 'O' */
	{0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}, /* 'P' */
	{0x3C,0x66,0x66,0x66,0x6A,0x6C,0x36,0x00}, /* 'Q' */
	{0x7C,0x66,0x66,0x7C,0x6C,0x66,0x66,0x00}, /* 'R' */
	{0x3C,0x66,0x60,0x3C,0x06,0x66,0x3C,0x00}, /* 'S' */
	{0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* 'T' */
	{0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}, /* 'U' */
	{0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}, /* 'V' */
	{0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, /* 'W' */
	{0x66,0x66,0x3C,0x18,0x3C,0x66,0x66,0x00}, /* 'X' */
	{0x66,0x66,0x66,0x3C,0x18,0x18,0x18,0x00}, /* 'Y' */
	{0x7E,0x06,0x0C,0x18,0x30,0x60,0x7E,0x00}, /* 'Z' */
	{0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* '[' */
	{0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, /* '\' */
	{0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* ']' */
	{0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, /* '^' */
	{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF}, /* '_' */
};

static double now_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint32_t hsv_argb(double h, double s, double v)
{
	double c = v * s;
	double x = c * (1.0 - fabs(fmod(h / 60.0, 2.0) - 1.0));
	double m = v - c;
	double r = 0, g = 0, b = 0;

	h = fmod(h, 360.0);
	if (h < 0)
		h += 360.0;
	if (h < 60)       { r = c; g = x; }
	else if (h < 120) { r = x; g = c; }
	else if (h < 180) { g = c; b = x; }
	else if (h < 240) { g = x; b = c; }
	else if (h < 300) { r = x; b = c; }
	else              { r = c; b = x; }

	return 0xFF000000U |
	       (((uint32_t)((r + m) * 255.0) & 0xFFU) << 16) |
	       (((uint32_t)((g + m) * 255.0) & 0xFFU) << 8) |
	       ((uint32_t)((b + m) * 255.0) & 0xFFU);
}

struct cpu_sample {
	uint64_t total;
	uint64_t idle;
};

static void read_cpu_sample(struct cpu_sample *s)
{
	FILE *f = fopen("/proc/stat", "r");
	unsigned long long u = 0, n = 0, sy = 0, id = 0, io = 0, ir = 0, si = 0, st = 0;

	if (!f)
		return;
	if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
		   &u, &n, &sy, &id, &io, &ir, &si, &st) >= 4) {
		s->idle = id + io;
		s->total = u + n + sy + id + io + ir + si + st;
	}
	fclose(f);
}

static int read_cpu_temp_c(void)
{
	const char *paths[] = {
		"/sys/class/hwmon/hwmon0/temp2_input",
		"/sys/class/hwmon/hwmon1/temp2_input",
		"/sys/class/thermal/thermal_zone0/temp",
	};
	size_t i;

	for (i = 0; i < 3; i++) {
		FILE *f = fopen(paths[i], "r");
		int val = 0;

		if (f) {
			if (fscanf(f, "%d", &val) == 1 && val > 1000) {
				fclose(f);
				return val / 1000;
			}
			fclose(f);
		}
	}
	return 0;
}

static int glyph_index(char ch)
{
	if (ch >= 'a' && ch <= 'z')
		ch = (char)(ch - 'a' + 'A');
	if (ch < 0x20 || ch > 0x5F)
		return 0;
	return (int)(ch - 0x20);
}

struct gpu_surface {
	uint32_t handle;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint64_t size;
};

struct wl_prime_buf {
	struct gpu_surface surf;
	int prime_fd;
	struct wl_shm_pool *pool;
	struct wl_buffer *buffer;
	bool busy;
};

struct demo_ctx {
	int drm_fd;
	struct drm_fugu_2d_op ops[MAX_OPS];
	uint32_t num_ops;

	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct xdg_wm_base *wm_base;
	struct zxdg_decoration_manager_v1 *deco_mgr;

	struct wl_surface *surface;
	struct xdg_surface *xdg_surface;
	struct xdg_toplevel *xdg_toplevel;
	struct zxdg_toplevel_decoration_v1 *deco;
	struct wl_callback *frame_cb;
	bool configured;
	bool frame_pending;

	struct wl_prime_buf bufs[2];
	struct gpu_surface hud_bo;
	struct gpu_surface glyph16_bo;
	struct gpu_surface glyph24_bo;
	struct gpu_surface sprites_bo;
	struct gpu_surface marquee_bo[2];
};

static void flush_ops(struct demo_ctx *ctx)
{
	struct drm_fugu_tla_submit sub;

	if (!ctx->num_ops)
		return;
	memset(&sub, 0, sizeof(sub));
	sub.ops_ptr = (uint64_t)(uintptr_t)ctx->ops;
	sub.num_ops = ctx->num_ops;
	(void)ioctl(ctx->drm_fd, DRM_IOCTL_FUGU_TLA_SUBMIT, &sub);
	ctx->num_ops = 0;
}

static void push_fill(struct demo_ctx *ctx, const struct gpu_surface *dst,
		      int x, int y, int w, int h, uint32_t color, uint16_t rop4)
{
	struct drm_fugu_2d_op *op;

	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > (int)dst->width)  w = (int)dst->width - x;
	if (y + h > (int)dst->height) h = (int)dst->height - y;
	if (w <= 0 || h <= 0)
		return;
	if (ctx->num_ops >= MAX_OPS)
		flush_ops(ctx);

	op = &ctx->ops[ctx->num_ops++];
	memset(op, 0, sizeof(*op));
	op->op = FUGU_2D_OP_FILL;
	op->fmt = FUGU_PIXFMT_ARGB8888;
	op->dst_handle = dst->handle;
	op->dst_stride = dst->stride;
	op->dst_x = (uint32_t)x;
	op->dst_y = (uint32_t)y;
	op->w = (uint32_t)w;
	op->h = (uint32_t)h;
	op->color = color;
	op->rop4 = rop4;
}

static void push_blit(struct demo_ctx *ctx, const struct gpu_surface *dst,
		      const struct gpu_surface *src,
		      int sx, int sy, int dx, int dy, int w, int h)
{
	struct drm_fugu_2d_op *op;

	if (dx < 0) { sx -= dx; w += dx; dx = 0; }
	if (dy < 0) { sy -= dy; h += dy; dy = 0; }
	if (sx < 0) { dx -= sx; w += sx; sx = 0; }
	if (sy < 0) { dy -= sy; h += sy; sy = 0; }
	if (dx + w > (int)dst->width)  w = (int)dst->width - dx;
	if (dy + h > (int)dst->height) h = (int)dst->height - dy;
	if (sx + w > (int)src->width)  w = (int)src->width - sx;
	if (sy + h > (int)src->height) h = (int)src->height - sy;
	if (w <= 0 || h <= 0)
		return;
	if (ctx->num_ops >= MAX_OPS)
		flush_ops(ctx);

	op = &ctx->ops[ctx->num_ops++];
	memset(op, 0, sizeof(*op));
	op->op = FUGU_2D_OP_BLIT;
	op->fmt = FUGU_PIXFMT_ARGB8888;
	op->dst_handle = dst->handle;
	op->src_handle = src->handle;
	op->dst_stride = dst->stride;
	op->src_stride = src->stride;
	op->src_x = (uint32_t)sx;
	op->src_y = (uint32_t)sy;
	op->dst_x = (uint32_t)dx;
	op->dst_y = (uint32_t)dy;
	op->w = (uint32_t)w;
	op->h = (uint32_t)h;
}

static int alloc_gpu_surface(int drm_fd, uint32_t w, uint32_t h,
			     struct gpu_surface *out)
{
	struct drm_fugu_gem_create cr;
	uint32_t stride = ((w * 4U) + 63U) & ~63U;

	memset(&cr, 0, sizeof(cr));
	cr.size = (uint64_t)stride * h;
	cr.flags = 0;
	if (ioctl(drm_fd, DRM_IOCTL_FUGU_GEM_CREATE, &cr) < 0)
		return -1;

	out->handle = cr.handle;
	out->width = w;
	out->height = h;
	out->stride = stride;
	out->size = cr.size;
	return 0;
}

static void build_glyph_atlas_gpu(struct demo_ctx *ctx, struct gpu_surface *out, int scale)
{
	int gw = 8 * scale;
	int gh = 8 * scale;
	static const uint32_t row_fg[4] = {
		0xFFF8FAFCU, /* White */
		0xFF38BDF8U, /* Cyan */
		0xFFFBBF24U, /* Gold */
		0xFF4ADE80U, /* Emerald */
	};
	static const uint32_t row_bg[4] = {
		0xFF0B132BU,
		0xFF0B132BU,
		0xFF0B132BU,
		0xFF091024U,
	};
	int r, g, y, x;

	alloc_gpu_surface(ctx->drm_fd, (uint32_t)(64 * gw + 4),
			  (uint32_t)(4 * gh + 4), out);
	for (r = 0; r < 4; r++) {
		push_fill(ctx, out, 0, r * gh, 64 * gw, gh, row_bg[r], 0);
		for (g = 0; g < 64; g++) {
			for (y = 0; y < 8; y++) {
				uint8_t bits = font8x8[g][y];

				for (x = 0; x < 8; x++) {
					if (bits & (0x80U >> x)) {
						push_fill(ctx, out,
							  g * gw + x * scale + 1,
							  r * gh + y * scale + 1,
							  scale, scale, 0xFF020617U, 0);
						push_fill(ctx, out,
							  g * gw + x * scale,
							  r * gh + y * scale,
							  scale, scale, row_fg[r], 0);
					}
				}
			}
		}
	}
	flush_ops(ctx);
}

static void blit_text_gpu(struct demo_ctx *ctx, const struct gpu_surface *dst,
			  const struct gpu_surface *atlas, int scale, int adv,
			  int color_row, int x, int y, const char *str)
{
	int gw = 8 * scale;
	int gh = 8 * scale;
	int cx = x;

	for (; *str; str++) {
		int idx = glyph_index(*str);

		push_blit(ctx, dst, atlas, idx * gw, color_row * gh, cx, y, gw, gh);
		cx += adv;
	}
}

static void build_sprite_atlas_gpu(struct demo_ctx *ctx, struct gpu_surface *out)
{
	const int S = 72;
	int i, y, x;

	alloc_gpu_surface(ctx->drm_fd, (uint32_t)(8 * S), (uint32_t)S, out);
	for (i = 0; i < 8; i++) {
		uint32_t c1 = hsv_argb(i * 45.0, 0.85, 0.95);
		uint32_t c2 = hsv_argb(i * 45.0 + 25.0, 0.90, 0.45);
		int bx = i * S;

		push_fill(ctx, out, bx, 0, S, S, 0xFFF8FAFCU, 0);
		push_fill(ctx, out, bx + 2, 2, S - 4, S - 4, 0xFF0F172AU, 0);
		for (y = 0; y < 4; y++) {
			for (x = 0; x < 4; x++) {
				push_fill(ctx, out, bx + 6 + x * 15, 6 + y * 15,
					  14, 14, ((x + y) & 1) ? c1 : c2, 0);
			}
		}
		push_fill(ctx, out, bx + 8, 8, 6, 6, 0xFFFFFFFFU, 0);
	}
	flush_ops(ctx);
}

/* Wayland protocol callbacks */
static void buffer_release(void *data, struct wl_buffer *buffer)
{
	struct wl_prime_buf *pb = data;

	(void)buffer;
	pb->busy = false;
}

static const struct wl_buffer_listener buffer_listener = {
	.release = buffer_release,
};

static void xdg_wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial)
{
	(void)data;
	xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
	.ping = xdg_wm_base_ping,
};

static void xdg_surface_configure(void *data, struct xdg_surface *xdg_surface,
				  uint32_t serial)
{
	struct demo_ctx *ctx = data;

	xdg_surface_ack_configure(xdg_surface, serial);
	ctx->configured = true;
}

static const struct xdg_surface_listener xdg_surface_listener = {
	.configure = xdg_surface_configure,
};

static void xdg_toplevel_configure(void *data, struct xdg_toplevel *toplevel,
				   int32_t w, int32_t h, struct wl_array *states)
{
	(void)data;
	(void)toplevel;
	(void)w;
	(void)h;
	(void)states;
}

static void xdg_toplevel_close(void *data, struct xdg_toplevel *toplevel)
{
	(void)data;
	(void)toplevel;
	g_stop = 1;
}

static const struct xdg_toplevel_listener xdg_toplevel_listener = {
	.configure = xdg_toplevel_configure,
	.close = xdg_toplevel_close,
};

static void frame_done(void *data, struct wl_callback *cb, uint32_t time_ms)
{
	struct demo_ctx *ctx = data;

	(void)time_ms;
	if (cb)
		wl_callback_destroy(cb);
	ctx->frame_cb = NULL;
	ctx->frame_pending = false;
}

static const struct wl_callback_listener frame_listener = {
	.done = frame_done,
};

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
			    const char *iface, uint32_t ver)
{
	struct demo_ctx *ctx = data;

	(void)ver;
	if (strcmp(iface, wl_compositor_interface.name) == 0) {
		ctx->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
	} else if (strcmp(iface, wl_shm_interface.name) == 0) {
		ctx->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
	} else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
		ctx->wm_base = wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(ctx->wm_base, &wm_base_listener, ctx);
	} else if (strcmp(iface, zxdg_decoration_manager_v1_interface.name) == 0) {
		ctx->deco_mgr = wl_registry_bind(reg, name,
						 &zxdg_decoration_manager_v1_interface, 1);
	}
}

static void registry_remove(void *data, struct wl_registry *reg, uint32_t name)
{
	(void)data;
	(void)reg;
	(void)name;
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_remove,
};

struct sprite {
	double x, y, vx, vy;
	int kind;
};

struct star {
	double x, y, speed;
	int size;
	uint32_t color;
};

static int setup_uinput_abs_pointer(void)
{
	struct uinput_setup usetup;
	struct uinput_abs_setup abs_x, abs_y;
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0)
		return -1;

	(void)ioctl(fd, UI_SET_EVBIT, EV_KEY);
	(void)ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
	(void)ioctl(fd, UI_SET_EVBIT, EV_ABS);
	(void)ioctl(fd, UI_SET_ABSBIT, ABS_X);
	(void)ioctl(fd, UI_SET_ABSBIT, ABS_Y);

	memset(&abs_x, 0, sizeof(abs_x));
	abs_x.code = ABS_X;
	abs_x.absinfo.minimum = 0;
	abs_x.absinfo.maximum = 1919;
	(void)ioctl(fd, UI_ABS_SETUP, &abs_x);

	memset(&abs_y, 0, sizeof(abs_y));
	abs_y.code = ABS_Y;
	abs_y.absinfo.minimum = 0;
	abs_y.absinfo.maximum = 1079;
	(void)ioctl(fd, UI_ABS_SETUP, &abs_y);

	memset(&usetup, 0, sizeof(usetup));
	usetup.id.bustype = BUS_VIRTUAL;
	usetup.id.vendor = 0x18D1;
	usetup.id.product = 0x4EE0;
	snprintf(usetup.name, sizeof(usetup.name), "fugu-wayland-demo-pointer");

	if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 ||
	    ioctl(fd, UI_DEV_CREATE) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static void emit_uinput_pos(int fd, int x, int y)
{
	struct input_event ev[3];

	if (fd < 0)
		return;
	memset(ev, 0, sizeof(ev));
	ev[0].type = EV_ABS;
	ev[0].code = ABS_X;
	ev[0].value = x;
	ev[1].type = EV_ABS;
	ev[1].code = ABS_Y;
	ev[1].value = y;
	ev[2].type = EV_SYN;
	ev[2].code = SYN_REPORT;
	ev[2].value = 0;
	if (write(fd, ev, sizeof(ev)) < 0) {
		/* best-effort virtual cursor update */
	}
}

int main(int argc, char **argv)
{
	bool orbit_cursor = (argc > 1 && strcmp(argv[1], "--orbit-cursor") == 0);
	int uinput_fd = -1;
	struct demo_ctx ctx;
	struct sprite sp[NUM_SPRITES];
	struct star stars[NUM_STARS];
	static const char marquee_msg[] =
		"NATIVE WAYLAND (XDG-SHELL + WL_SURFACE_FRAME)  ***  ZERO-COPY PRIME GEM -> WL_SHM_POOL  ***  "
		"100% OPEN-SOURCE POWERVR G6430 META2 FIRMWARE + ATOMIC KMS + PSB_GTT + 64X64 HW CURSOR  ***  "
		"MAINLINE LINUX 6.18.67 X86_64 + UBUNTU 26.04 LTS ON NEXUS PLAYER  ***  ";
	size_t marquee_idx = 0;
	int marquee_px_rem = 0;
	int m_idx = 0;

	struct cpu_sample cpu_prev = {0}, cpu_cur = {0};
	double cpu_pct = 0.0, fps_disp = 60.0;
	int temp_c = 0;
	uint64_t kicks_total = 0, ops_total = 0, vbl_total = 0;
	uint64_t kicks_prev = 0, ops_prev = 0, vbl_prev = 0;
	uint64_t kicks_rate = 0, ops_rate = 0, vbl_rate = 0;

	double t_stat;
	unsigned int frames_since_stat = 0;
	uint64_t frame_no = 0;
	int i;

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);
	memset(&ctx, 0, sizeof(ctx));

	ctx.drm_fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
	if (ctx.drm_fd < 0)
		ctx.drm_fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	if (ctx.drm_fd < 0) {
		perror("open(/dev/dri/renderD128)");
		return 1;
	}

	ctx.display = wl_display_connect(NULL);
	if (!ctx.display) {
		fprintf(stderr, "fugu_wayland_demo: cannot connect to Wayland display\n");
		return 1;
	}

	ctx.registry = wl_display_get_registry(ctx.display);
	wl_registry_add_listener(ctx.registry, &registry_listener, &ctx);
	wl_display_roundtrip(ctx.display);

	if (!ctx.compositor || !ctx.shm || !ctx.wm_base) {
		fprintf(stderr, "fugu_wayland_demo: missing Wayland globals\n");
		return 1;
	}

	/* Allocate double-buffered GPU GEM BOs and export as zero-copy PRIME fds */
	for (i = 0; i < 2; i++) {
		if (alloc_gpu_surface(ctx.drm_fd, WIN_W, WIN_H, &ctx.bufs[i].surf) < 0) {
			fprintf(stderr, "alloc_gpu_surface failed\n");
			return 1;
		}
		if (drmPrimeHandleToFD(ctx.drm_fd, ctx.bufs[i].surf.handle,
				       DRM_CLOEXEC | DRM_RDWR,
				       &ctx.bufs[i].prime_fd) < 0) {
			perror("drmPrimeHandleToFD");
			return 1;
		}
		ctx.bufs[i].pool = wl_shm_create_pool(ctx.shm,
						      ctx.bufs[i].prime_fd,
						      (int32_t)ctx.bufs[i].surf.size);
		ctx.bufs[i].buffer = wl_shm_pool_create_buffer(ctx.bufs[i].pool, 0,
							       WIN_W, WIN_H, WIN_STRIDE,
							       WL_SHM_FORMAT_XRGB8888);
		wl_buffer_add_listener(ctx.bufs[i].buffer, &buffer_listener, &ctx.bufs[i]);
	}

	alloc_gpu_surface(ctx.drm_fd, WIN_W, 172, &ctx.hud_bo);
	alloc_gpu_surface(ctx.drm_fd, WIN_W + 32, MARQUEE_H, &ctx.marquee_bo[0]);
	alloc_gpu_surface(ctx.drm_fd, WIN_W + 32, MARQUEE_H, &ctx.marquee_bo[1]);
	build_glyph_atlas_gpu(&ctx, &ctx.glyph16_bo, 2);
	build_glyph_atlas_gpu(&ctx, &ctx.glyph24_bo, 3);
	build_sprite_atlas_gpu(&ctx, &ctx.sprites_bo);
	push_fill(&ctx, &ctx.marquee_bo[0], 0, 0, WIN_W + 32, MARQUEE_H, 0xFF091024U, 0);
	push_fill(&ctx, &ctx.marquee_bo[1], 0, 0, WIN_W + 32, MARQUEE_H, 0xFF091024U, 0);
	flush_ops(&ctx);

	ctx.surface = wl_compositor_create_surface(ctx.compositor);
	ctx.xdg_surface = xdg_wm_base_get_xdg_surface(ctx.wm_base, ctx.surface);
	xdg_surface_add_listener(ctx.xdg_surface, &xdg_surface_listener, &ctx);
	ctx.xdg_toplevel = xdg_surface_get_toplevel(ctx.xdg_surface);
	xdg_toplevel_add_listener(ctx.xdg_toplevel, &xdg_toplevel_listener, &ctx);
	xdg_toplevel_set_title(ctx.xdg_toplevel,
			       "Open-Rogue PowerVR G6430 — Native Wayland + Zero-Copy PRIME 2D TLA Showcase");
	xdg_toplevel_set_app_id(ctx.xdg_toplevel, "fugu-wayland-demo");

	if (ctx.deco_mgr) {
		ctx.deco = zxdg_decoration_manager_v1_get_toplevel_decoration(
			ctx.deco_mgr, ctx.xdg_toplevel);
		zxdg_toplevel_decoration_v1_set_mode(
			ctx.deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	}

	wl_surface_commit(ctx.surface);
	while (!ctx.configured && !g_stop)
		wl_display_dispatch(ctx.display);

	for (i = 0; i < NUM_SPRITES; i++) {
		sp[i].x = 36.0 + (i * 37) % (WIN_W - 130);
		sp[i].y = 188.0 + (i * 53) % (WIN_H - 310);
		sp[i].vx = ((i & 1) ? 1.0 : -1.0) * (2.2 + (i % 5) * 0.65);
		sp[i].vy = ((i & 2) ? 1.0 : -1.0) * (1.8 + (i % 4) * 0.60);
		sp[i].kind = i & 7;
	}

	for (i = 0; i < NUM_STARS; i++) {
		int layer = (i % 3) + 1;

		stars[i].x = (double)((i * 97) % WIN_W);
		stars[i].y = 175.0 + (double)((i * 61) % (WIN_H - 235));
		stars[i].speed = 1.2 * layer;
		stars[i].size = layer + 1;
		stars[i].color = (layer == 3) ? 0xFFE2E8F0U :
				 (layer == 2) ? 0xFF64748BU : 0xFF334155U;
	}

	{
		struct drm_fugu_get_info inf;

		if (ioctl(ctx.drm_fd, DRM_IOCTL_FUGU_GET_INFO, &inf) == 0) {
			kicks_total = kicks_prev = inf.tla_kicks_done;
			ops_total = ops_prev = inf.ops_submitted;
			vbl_total = vbl_prev = inf.vblank_irqs;
		}
	}
	if (orbit_cursor)
		uinput_fd = setup_uinput_abs_pointer();

	read_cpu_sample(&cpu_prev);
	temp_c = read_cpu_temp_c();
	t_stat = now_sec();

	while (!g_stop) {
		while (ctx.frame_pending && !g_stop) {
			if (wl_display_dispatch(ctx.display) < 0) {
				g_stop = 1;
				break;
			}
		}
		if (g_stop)
			break;

		int bidx = !ctx.bufs[0].busy ? 0 : (!ctx.bufs[1].busy ? 1 : 0);
		struct wl_prime_buf *target = &ctx.bufs[bidx];
		struct gpu_surface *dst = &target->surf;
		double phase = (double)frame_no * 0.045;
		const int play_top = 172;
		const int play_bot = WIN_H - MARQUEE_H - 6;

		/* 1. Clear playfield on PowerVR G6430 TLA */
		push_fill(&ctx, dst, 0, play_top, WIN_W, play_bot - play_top,
			  0xFF060B19U, 0);

		/* 2. Animated 45-bar rainbow plasma spectrum */
		for (i = 0; i < 45; i++) {
			double s1 = sin(phase * 1.4 + i * 0.22);
			double s2 = cos(phase * 0.8 - i * 0.13);
			int bh = 64 + (int)((s1 * 0.5 + s2 * 0.5 + 1.0) * 135.0);
			int bx = 18 + i * 24;
			int by = play_bot - bh;

			push_fill(&ctx, dst, bx, by, 20, bh,
				  hsv_argb(fmod(i * 8.0 + frame_no * 1.8, 360.0), 0.78, 0.40), 0);
			push_fill(&ctx, dst, bx, by, 20, 5,
				  hsv_argb(fmod(i * 8.0 + frame_no * 1.8, 360.0), 0.88, 0.95), 0);
		}

		/* 3. Parallax starfield */
		for (i = 0; i < NUM_STARS; i++) {
			stars[i].x -= stars[i].speed;
			if (stars[i].x < 0)
				stars[i].x += WIN_W;
			push_fill(&ctx, dst, (int)stars[i].x, (int)stars[i].y,
				  stars[i].size, stars[i].size, stars[i].color, 0);
		}

		/* 4. Bouncing 72x72 sprites from offscreen GEM BO */
		for (i = 0; i < NUM_SPRITES; i++) {
			sp[i].x += sp[i].vx;
			sp[i].y += sp[i].vy;
			if (sp[i].x < 8.0) { sp[i].x = 8.0; sp[i].vx = -sp[i].vx; }
			else if (sp[i].x > WIN_W - 80.0) { sp[i].x = WIN_W - 80.0; sp[i].vx = -sp[i].vx; }
			if (sp[i].y < play_top + 8.0) { sp[i].y = play_top + 8.0; sp[i].vy = -sp[i].vy; }
			else if (sp[i].y > play_bot - 80.0) { sp[i].y = play_bot - 80.0; sp[i].vy = -sp[i].vy; }

			push_blit(&ctx, dst, &ctx.sprites_bo, sp[i].kind * 72, 0,
				  (int)sp[i].x, (int)sp[i].y, 72, 72);
		}

		/* 5. Hardware ROP4 GXxor (0x5A5A) spotlight prisms */
		{
			int beam1_x = (int)((WIN_W - 180) * (0.5 + 0.5 * sin(phase * 0.75)));
			int beam2_y = play_top + 20 +
				      (int)((play_bot - play_top - 120) * (0.5 + 0.5 * cos(phase * 0.95)));

			push_fill(&ctx, dst, beam1_x, play_top, 180,
				  play_bot - play_top, 0x001B4332U, 0x5A5AU);
			push_fill(&ctx, dst, 0, beam2_y, WIN_W, 92,
				  0x003B1C32U, 0x5A5AU);
		}

		/* 6. Ping-pong hardware TLA scrolling marquee */
		{
			int m_next = m_idx ^ 1;

			push_blit(&ctx, &ctx.marquee_bo[m_next], &ctx.marquee_bo[m_idx],
				  4, 0, 0, 0, WIN_W + 28, MARQUEE_H);
			push_fill(&ctx, &ctx.marquee_bo[m_next], WIN_W + 28, 0, 4, MARQUEE_H,
				  0xFF091024U, 0);
			m_idx = m_next;
		}
		marquee_px_rem -= 4;
		if (marquee_px_rem <= 0) {
			char ch[2] = { marquee_msg[marquee_idx], '\0' };

			marquee_idx = (marquee_idx + 1U) % (sizeof(marquee_msg) - 1U);
			push_fill(&ctx, &ctx.marquee_bo[m_idx], WIN_W, 0, 32, MARQUEE_H,
				  0xFF091024U, 0);
			blit_text_gpu(&ctx, &ctx.marquee_bo[m_idx], &ctx.glyph24_bo,
				      3, 24, 3, WIN_W, 12, ch);
			marquee_px_rem = 24;
		}
		push_fill(&ctx, dst, 0, play_bot, WIN_W, 3, 0xFF38BDF8U, 0);
		push_blit(&ctx, dst, &ctx.marquee_bo[m_idx], 0, 0, 0, play_bot + 3,
			  WIN_W, MARQUEE_H);

		/* 7. Telemetry HUD rendered entirely via GPU glyph atlas blits */
		if (frame_no == 0 || frames_since_stat == 0) {
			char line1[96], line2[96], line3[96];

			push_fill(&ctx, &ctx.hud_bo, 0, 0, WIN_W, play_top - 3,
				  0xFF0B132BU, 0);
			push_fill(&ctx, &ctx.hud_bo, 0, play_top - 3, WIN_W, 3,
				  0xFF4ADE80U, 0);

			blit_text_gpu(&ctx, &ctx.hud_bo, &ctx.glyph24_bo, 3, 24, 3, 18, 16,
				      "NATIVE WAYLAND + G6430 PRIME 2D DEMO");

			snprintf(line1, sizeof(line1),
				 "FPS: %5.1f  |  TLA KICKS: %-7llu (%3llu/S)  |  VBLANK: %llu/S",
				 fps_disp,
				 (unsigned long long)kicks_total,
				 (unsigned long long)kicks_rate,
				 (unsigned long long)vbl_rate);
			snprintf(line2, sizeof(line2),
				 "2D OPS/SEC: %-7llu  |  Z3560 CPU: %4.1f%%  |  DIE TEMP: %2d C",
				 (unsigned long long)ops_rate, cpu_pct, temp_c);
			snprintf(line3, sizeof(line3),
				 "WAYLAND XDG-SHELL + ZERO-COPY PRIME DMA-BUF + ATOMIC KMS");

			blit_text_gpu(&ctx, &ctx.hud_bo, &ctx.glyph16_bo, 2, 15, 2, 18, 58, line1);
			blit_text_gpu(&ctx, &ctx.hud_bo, &ctx.glyph16_bo, 2, 15, 0, 18, 90, line2);
			blit_text_gpu(&ctx, &ctx.hud_bo, &ctx.glyph16_bo, 2, 15, 1, 18, 124, line3);
		}
		push_blit(&ctx, dst, &ctx.hud_bo, 0, 0, 0, 0, WIN_W, play_top);

		/* Dispatch entire frame to PowerVR G6430 TLA and sync cache for compositor */
		flush_ops(&ctx);
		{
			struct drm_fugu_gem_cpu_sync syn = {
				.handle = dst->handle,
				.offset = 0,
				.length = dst->size,
			};
			(void)ioctl(ctx.drm_fd, DRM_IOCTL_FUGU_GEM_CPU_SYNC, &syn);
		}

		/* Request next 60 Hz Wayland frame callback and commit PRIME wl_buffer */
		ctx.frame_cb = wl_surface_frame(ctx.surface);
		wl_callback_add_listener(ctx.frame_cb, &frame_listener, &ctx);
		ctx.frame_pending = true;
		target->busy = true;

		wl_surface_attach(ctx.surface, target->buffer, 0, 0);
		wl_surface_damage_buffer(ctx.surface, 0, 0, WIN_W, WIN_H);
		wl_surface_commit(ctx.surface);
		wl_display_flush(ctx.display);

		if (uinput_fd >= 0) {
			int cx = 1524 + (int)(260.0 * sin(phase * 0.55));
			int cy = 720 + (int)(220.0 * sin(phase * 1.10));

			emit_uinput_pos(uinput_fd, cx, cy);
		}

		/* Process any pending Wayland events without blocking if ready */
		while (wl_display_prepare_read(ctx.display) != 0)
			wl_display_dispatch_pending(ctx.display);
		wl_display_cancel_read(ctx.display);

		frames_since_stat++;
		frame_no++;

		{
			double t = now_sec();

			if (t - t_stat >= 0.35) {
				double dt_s = t - t_stat;
				struct drm_fugu_get_info inf;

				fps_disp = (double)frames_since_stat / dt_s;
				frames_since_stat = 0;

				if (ioctl(ctx.drm_fd, DRM_IOCTL_FUGU_GET_INFO, &inf) == 0) {
					kicks_total = inf.tla_kicks_done;
					ops_total = inf.ops_submitted;
					vbl_total = inf.vblank_irqs;
					kicks_rate = (uint64_t)((kicks_total - kicks_prev) / dt_s);
					ops_rate = (uint64_t)((ops_total - ops_prev) / dt_s);
					vbl_rate = (uint64_t)((vbl_total - vbl_prev) / dt_s);
					kicks_prev = kicks_total;
					ops_prev = ops_total;
					vbl_prev = vbl_total;
				}

				read_cpu_sample(&cpu_cur);
				if (cpu_cur.total > cpu_prev.total) {
					uint64_t dtot = cpu_cur.total - cpu_prev.total;
					uint64_t didl = cpu_cur.idle - cpu_prev.idle;

					cpu_pct = 100.0 * (double)(dtot - didl) / (double)dtot;
				}
				cpu_prev = cpu_cur;
				temp_c = read_cpu_temp_c();
				t_stat = t;
			}
		}
	}

	if (uinput_fd >= 0) {
		(void)ioctl(uinput_fd, UI_DEV_DESTROY);
		close(uinput_fd);
	}
	wl_display_disconnect(ctx.display);
	close(ctx.drm_fd);
	return 0;
}
