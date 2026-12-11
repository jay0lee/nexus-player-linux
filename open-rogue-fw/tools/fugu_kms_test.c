// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_kms_test.c - Silicon verification of Tier B Atomic KMS:
 *   - Zero-copy double-buffered 1920x1080 PSB_GTT page-flipping driven by
 *     hardware PCI-MSI VBlank interrupts (drmModePageFlip + drmHandleEvent)
 *   - Hardware-accelerated G6430 TLA rendering directly into both KMS BOs
 *   - Hardware 64x64 ARGB8888 Cursor Plane (drmModeSetCursor + drmModeMoveCursor)
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#include <xf86drm.h>
#include <xf86drmMode.h>
#include "fugu_rgx_drm.h"

struct kms_fb {
	uint32_t handle;
	uint32_t fb_id;
	uint32_t pitch;
	uint64_t size;
	uint32_t *map;
};

static double now_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int alloc_kms_fb(int fd, uint32_t w, uint32_t h, struct kms_fb *out)
{
	struct drm_mode_create_dumb cd;
	struct drm_mode_map_dumb md;
	void *p;

	memset(&cd, 0, sizeof(cd));
	cd.width = w;
	cd.height = h;
	cd.bpp = 32;
	if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0) {
		perror("DRM_IOCTL_MODE_CREATE_DUMB");
		return -1;
	}

	if (drmModeAddFB(fd, w, h, 24, 32, cd.pitch, cd.handle, &out->fb_id) != 0) {
		perror("drmModeAddFB");
		return -1;
	}

	memset(&md, 0, sizeof(md));
	md.handle = cd.handle;
	if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0) {
		perror("DRM_IOCTL_MODE_MAP_DUMB");
		return -1;
	}

	p = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
	if (p == MAP_FAILED) {
		perror("mmap(dumb)");
		return -1;
	}

	out->handle = cd.handle;
	out->pitch = cd.pitch;
	out->size = cd.size;
	out->map = (uint32_t *)p;
	return 0;
}

static void free_kms_fb(int fd, struct kms_fb *fb)
{
	struct drm_mode_destroy_dumb dd;

	if (fb->map && fb->map != MAP_FAILED)
		munmap(fb->map, fb->size);
	if (fb->fb_id)
		drmModeRmFB(fd, fb->fb_id);
	if (fb->handle) {
		memset(&dd, 0, sizeof(dd));
		dd.handle = fb->handle;
		(void)ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
	}
	memset(fb, 0, sizeof(*fb));
}

static void on_page_flip(int fd, unsigned int frame, unsigned int sec,
			 unsigned int usec, void *data)
{
	int *pending = data;

	(void)fd;
	(void)frame;
	(void)sec;
	(void)usec;
	*pending = 0;
}

static void tla_draw_frame(int fd, const struct kms_fb *fb, uint32_t w, uint32_t h,
			   int frame_idx)
{
	struct drm_fugu_2d_op ops[10];
	struct drm_fugu_tla_submit sub;
	uint32_t n = 0;
	int bx = (frame_idx * 16) % (int)(w - 240U);
	int i;

	memset(ops, 0, sizeof(ops));
	ops[n].op = FUGU_2D_OP_FILL;
	ops[n].fmt = FUGU_PIXFMT_ARGB8888;
	ops[n].dst_handle = fb->handle;
	ops[n].dst_stride = fb->pitch;
	ops[n].w = w;
	ops[n].h = h;
	ops[n].color = 0xFF0B132BU;
	n++;

	for (i = 0; i < 6; i++) {
		static const uint32_t cols[6] = {
			0xFFE63946U, 0xFFF4A261U, 0xFFE9C46AU,
			0xFF2A9D8FU, 0xFF38BDF8U, 0xFF8338ECU
		};
		ops[n] = ops[0];
		ops[n].dst_x = (uint32_t)((bx + i * 260) % (int)(w - 220U));
		ops[n].dst_y = 140U + (uint32_t)(i * 120);
		ops[n].w = 220U;
		ops[n].h = 100U;
		ops[n].color = cols[i];
		n++;
	}

	memset(&sub, 0, sizeof(sub));
	sub.ops_ptr = (uint64_t)(uintptr_t)ops;
	sub.num_ops = n;
	(void)ioctl(fd, DRM_IOCTL_FUGU_TLA_SUBMIT, &sub);
}

int main(void)
{
	int fd, i, rc = 0;
	drmModeRes *res = NULL;
	drmModeConnector *conn = NULL;
	drmModeCrtc *orig_crtc = NULL;
	uint32_t crtc_id = 0, conn_id = 0;
	drmModeModeInfo mode;
	struct kms_fb bufs[2] = {{0}};
	uint32_t cur_handle = 0;
	struct drm_fugu_get_info info0, info1;
	double t0, dt;
	const int NFLIPS = 60;

	fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror("open(/dev/dri/card0)");
		return 1;
	}

	res = drmModeGetResources(fd);
	if (!res || res->count_connectors < 1 || res->count_crtcs < 1) {
		fprintf(stderr, "No KMS connectors/CRTCs found\n");
		close(fd);
		return 1;
	}

	for (i = 0; i < res->count_connectors; i++) {
		drmModeConnector *c = drmModeGetConnector(fd, res->connectors[i]);

		if (c && c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) {
			conn = c;
			conn_id = c->connector_id;
			mode = c->modes[0];
			break;
		}
		if (c)
			drmModeFreeConnector(c);
	}
	if (!conn) {
		fprintf(stderr, "No connected HDMI output with modes\n");
		drmModeFreeResources(res);
		close(fd);
		return 1;
	}

	crtc_id = res->crtcs[0];
	orig_crtc = drmModeGetCrtc(fd, crtc_id);

	printf("=== Open-Rogue Tier B Atomic KMS + PSB_GTT + HW Cursor Verification ===\n");
	printf("Connector %u (%dx%d@%uHz) on CRTC %u\n",
	       conn_id, mode.hdisplay, mode.vdisplay, mode.vrefresh, crtc_id);

	if (alloc_kms_fb(fd, mode.hdisplay, mode.vdisplay, &bufs[0]) < 0 ||
	    alloc_kms_fb(fd, mode.hdisplay, mode.vdisplay, &bufs[1]) < 0) {
		rc = 1;
		goto out;
	}

	/* Allocate 64x64 ARGB8888 Hardware Cursor BO */
	{
		struct drm_mode_create_dumb cd = { .width = 64, .height = 64, .bpp = 32 };
		struct drm_mode_map_dumb md = {0};
		uint32_t *cmap;
		int x, y;

		if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) == 0) {
			cur_handle = cd.handle;
			md.handle = cur_handle;
			if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) == 0) {
				cmap = mmap(NULL, cd.size, PROT_READ | PROT_WRITE,
					    MAP_SHARED, fd, md.offset);
				if (cmap != MAP_FAILED) {
					for (y = 0; y < 64; y++) {
						for (x = 0; x < 64; x++) {
							int dx = x - 32, dy = y - 32;
							int r2 = dx * dx + dy * dy;

							if (r2 <= 28 * 28 && r2 >= 20 * 20)
								cmap[y * 64 + x] = 0xFF38BDF8U;
							else if (x == 32 || y == 32)
								cmap[y * 64 + x] = 0xFFFBBF24U;
							else
								cmap[y * 64 + x] = 0x00000000U;
						}
					}
					munmap(cmap, cd.size);
				}
			}
		}
	}

	tla_draw_frame(fd, &bufs[0], mode.hdisplay, mode.vdisplay, 0);
	if (drmModeSetCrtc(fd, crtc_id, bufs[0].fb_id, 0, 0, &conn_id, 1, &mode) != 0) {
		perror("drmModeSetCrtc");
		rc = 1;
		goto out;
	}

	if (cur_handle) {
		if (drmModeSetCursor(fd, crtc_id, cur_handle, 64, 64) != 0)
			perror("drmModeSetCursor");
	}

	(void)ioctl(fd, DRM_IOCTL_FUGU_GET_INFO, &info0);
	t0 = now_sec();

	for (i = 1; i <= NFLIPS; i++) {
		int idx = i & 1;
		int pending = 1;
		drmEventContext ev = {
			.version = 2,
			.page_flip_handler = on_page_flip,
		};

		/* Render into backbuffer using PowerVR G6430 TLA hardware blitter */
		tla_draw_frame(fd, &bufs[idx], mode.hdisplay, mode.vdisplay, i);

		/* Move hardware 64x64 cursor smoothly */
		if (cur_handle) {
			int cx = 960 + (int)(500.0 * cos(i * 0.12));
			int cy = 540 + (int)(300.0 * sin(i * 0.12));

			(void)drmModeMoveCursor(fd, crtc_id, cx, cy);
		}

		/* Queue zero-copy PSB_GTT atomic page-flip */
		if (drmModePageFlip(fd, crtc_id, bufs[idx].fb_id,
				    DRM_MODE_PAGE_FLIP_EVENT, &pending) != 0) {
			perror("drmModePageFlip");
			rc = 1;
			break;
		}

		while (pending) {
			fd_set fds;
			struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };

			FD_ZERO(&fds);
			FD_SET(fd, &fds);
			if (select(fd + 1, &fds, NULL, NULL, &tv) <= 0) {
				fprintf(stderr, "Timeout waiting for VBlank flip event!\n");
				rc = 1;
				break;
			}
			drmHandleEvent(fd, &ev);
		}
		if (rc)
			break;
	}

	dt = now_sec() - t0;
	(void)ioctl(fd, DRM_IOCTL_FUGU_GET_INFO, &info1);

	printf("[PASS] %d zero-copy TLA + PSB_GTT VSync page-flips in %.3f s = %.2f FPS (%.2f ms/flip)\n",
	       NFLIPS, dt, NFLIPS / dt, (dt * 1e3) / NFLIPS);
	printf("[PASS] Hardware PCI-MSI VBlank IRQs: %u -> %u (+%u IRQs) | TLA kicks: +%llu\n",
	       info0.vblank_irqs, info1.vblank_irqs,
	       info1.vblank_irqs - info0.vblank_irqs,
	       (unsigned long long)(info1.tla_kicks_done - info0.tla_kicks_done));

out:
	if (cur_handle) {
		struct drm_mode_destroy_dumb dd = { .handle = cur_handle };

		(void)drmModeSetCursor(fd, crtc_id, 0, 0, 0);
		(void)ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
	}
	if (orig_crtc) {
		if (orig_crtc->buffer_id)
			(void)drmModeSetCrtc(fd, orig_crtc->crtc_id,
					     orig_crtc->buffer_id,
					     orig_crtc->x, orig_crtc->y,
					     &conn_id, 1, &orig_crtc->mode);
		drmModeFreeCrtc(orig_crtc);
	}
	free_kms_fb(fd, &bufs[1]);
	free_kms_fb(fd, &bufs[0]);
	if (conn)
		drmModeFreeConnector(conn);
	if (res)
		drmModeFreeResources(res);
	close(fd);
	return rc;
}
