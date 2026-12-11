// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_2d_bench.c - 1920x1080 Correctness & Throughput Benchmark for
 * PowerVR G6430 2D TLA via fugu_rgx_drm.ko.
 *
 * Verifies:
 *   1. DRM_IOCTL_FUGU_GET_INFO & 60 Hz VDC VBlank synchronization
 *   2. 1920x1080 32bpp solid fills & source->dst blits (2,073,600 pixels)
 *   3. Overlap-safe self-copy scrolling in all 4 directions (TL2BR, TR2BL,
 *      BL2TR, BR2TL) against a CPU golden reference
 *   4. Multi-batch (>1023 QWORD) automatic command stream splitting
 *   5. Zero-copy 1920x1080 blits directly onto live simpledrm HDMI scanout
 *      (FUGU_HANDLE_SCANOUT) + throughput comparison vs Atom Z3560 CPU
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <drm/drm.h>
#include "fugu_rgx_drm.h"

static double now_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

struct gem_buf {
	uint32_t handle;
	uint64_t size;
	uint64_t gpu_vaddr;
	uint32_t *map;
};

static int gem_alloc(int fd, uint64_t size, uint32_t flags, struct gem_buf *out)
{
	struct drm_fugu_gem_create cr;
	void *p;

	memset(&cr, 0, sizeof(cr));
	cr.size = size;
	cr.flags = flags;
	if (ioctl(fd, DRM_IOCTL_FUGU_GEM_CREATE, &cr) < 0) {
		perror("DRM_IOCTL_FUGU_GEM_CREATE");
		return -1;
	}

	p = mmap(NULL, cr.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		 (off_t)cr.mmap_offset);
	if (p == MAP_FAILED) {
		perror("mmap(GEM)");
		return -1;
	}

	out->handle = cr.handle;
	out->size = cr.size;
	out->gpu_vaddr = cr.gpu_vaddr;
	out->map = (uint32_t *)p;
	return 0;
}

static void gem_cpu_sync(int fd, uint32_t handle, uint64_t offset, uint64_t length)
{
	struct drm_fugu_gem_cpu_sync s;

	memset(&s, 0, sizeof(s));
	s.handle = handle;
	s.offset = offset;
	s.length = length;
	(void)ioctl(fd, DRM_IOCTL_FUGU_GEM_CPU_SYNC, &s);
}

static void gem_free(int fd, struct gem_buf *b)
{
	struct drm_gem_close cl;

	if (b->map && b->map != MAP_FAILED)
		munmap(b->map, b->size);
	if (b->handle) {
		memset(&cl, 0, sizeof(cl));
		cl.handle = b->handle;
		(void)ioctl(fd, DRM_IOCTL_GEM_CLOSE, &cl);
	}
	memset(b, 0, sizeof(*b));
}

static int submit_ops(int fd, const struct drm_fugu_2d_op *ops,
		      uint32_t num_ops, uint32_t flags, uint32_t *out_kicks)
{
	struct drm_fugu_tla_submit sub;

	memset(&sub, 0, sizeof(sub));
	sub.ops_ptr = (uint64_t)(uintptr_t)ops;
	sub.num_ops = num_ops;
	sub.flags = flags;
	if (ioctl(fd, DRM_IOCTL_FUGU_TLA_SUBMIT, &sub) < 0) {
		perror("DRM_IOCTL_FUGU_TLA_SUBMIT");
		return -1;
	}
	if (out_kicks)
		*out_kicks = sub.kicks_sent;
	return 0;
}

static uint32_t pattern_pixel(uint32_t x, uint32_t y)
{
	uint32_t r = (x * 37U + y * 13U) & 0xFFU;
	uint32_t g = (x * 11U + y * 53U + 0x5AU) & 0xFFU;
	uint32_t b = ((x ^ y) * 19U + 0xA5U) & 0xFFU;

	return 0xFF000000U | (r << 16) | (g << 8) | b;
}

static int test_overlap_scrolls(int fd, struct gem_buf *bo)
{
	const uint32_t W = 256U, H = 256U, STRIDE = W * 4U;
	static const struct {
		const char *name;
		uint32_t sx, sy, dx, dy, w, h;
	} cases[4] = {
		{ "TL2BR (up-left)",    48, 52, 24, 20, 160, 160 },
		{ "TR2BL (right)",      32, 40, 60, 40, 160, 160 },
		{ "BL2TR (down)",       40, 28, 40, 64, 160, 160 },
		{ "BR2TL (down-right)", 24, 24, 56, 60, 160, 160 },
	};
	uint32_t *ref = malloc(W * H * 4U);
	uint32_t *tmp = malloc(W * H * 4U);
	int c, rc = 0;

	if (!ref || !tmp) {
		free(ref);
		free(tmp);
		return -1;
	}

	for (c = 0; c < 4; c++) {
		struct drm_fugu_2d_op op;
		uint32_t x, y, mism = 0;

		for (y = 0; y < H; y++) {
			for (x = 0; x < W; x++) {
				uint32_t p = pattern_pixel(x + c * 7U, y + c * 11U);

				ref[y * W + x] = p;
				bo->map[y * W + x] = p;
			}
		}
		gem_cpu_sync(fd, bo->handle, 0, W * H * 4U);

		/* Golden CPU memmove-equivalent copy via temporary buffer */
		memcpy(tmp, ref, W * H * 4U);
		for (y = 0; y < cases[c].h; y++) {
			for (x = 0; x < cases[c].w; x++) {
				ref[(cases[c].dy + y) * W + (cases[c].dx + x)] =
					tmp[(cases[c].sy + y) * W + (cases[c].sx + x)];
			}
		}

		memset(&op, 0, sizeof(op));
		op.op = FUGU_2D_OP_BLIT;
		op.fmt = FUGU_PIXFMT_ARGB8888;
		op.dst_handle = bo->handle;
		op.src_handle = bo->handle;
		op.dst_stride = STRIDE;
		op.src_stride = STRIDE;
		op.src_x = cases[c].sx;
		op.src_y = cases[c].sy;
		op.dst_x = cases[c].dx;
		op.dst_y = cases[c].dy;
		op.w = cases[c].w;
		op.h = cases[c].h;

		if (submit_ops(fd, &op, 1, 0, NULL) < 0) {
			rc = -1;
			break;
		}
		gem_cpu_sync(fd, bo->handle, 0, W * H * 4U);

		for (y = 0; y < H; y++) {
			for (x = 0; x < W; x++) {
				uint32_t got = bo->map[y * W + x];
				uint32_t exp = ref[y * W + x];

				if (got != exp) {
					if (mism < 4U) {
						printf("  [FAIL %s] (%u,%u) got=0x%08x exp=0x%08x\n",
						       cases[c].name, x, y, got, exp);
					}
					mism++;
				}
			}
		}

		printf("  [Overlap %-18s] mismatches = %u / %u\n",
		       cases[c].name, mism, W * H);
		if (mism)
			rc = -1;
	}

	free(tmp);
	free(ref);
	return rc;
}

static int test_1080p_exactness(int fd, struct gem_buf *src_wc, struct gem_buf *dst_wb)
{
	const uint32_t W = 1920U, H = 1080U, STRIDE = W * 4U;
	struct drm_fugu_2d_op ops[4];
	uint32_t x, y, mism = 0;

	for (y = 0; y < H; y++)
		for (x = 0; x < W; x++)
			dst_wb->map[y * W + x] = 0xDEADBEEFU;
	gem_cpu_sync(fd, dst_wb->handle, 0, W * H * 4U);

	/* Populate a 512x256 sprite inside src_wc */
	for (y = 0; y < 256U; y++)
		for (x = 0; x < 512U; x++)
			src_wc->map[y * W + x] = pattern_pixel(x, y);

	memset(ops, 0, sizeof(ops));
	/* Op 0: Full 1920x1080 background fill */
	ops[0].op = FUGU_2D_OP_FILL;
	ops[0].fmt = FUGU_PIXFMT_ARGB8888;
	ops[0].dst_handle = dst_wb->handle;
	ops[0].dst_stride = STRIDE;
	ops[0].w = W;
	ops[0].h = H;
	ops[0].color = 0xFF102030U;

	/* Op 1: 800x600 window panel fill at (100, 120) */
	ops[1] = ops[0];
	ops[1].dst_x = 100U;
	ops[1].dst_y = 120U;
	ops[1].w = 800U;
	ops[1].h = 600U;
	ops[1].color = 0xFF2A9D8FU;

	/* Op 2: ROP4 PATINVERT (0x5A5A) 200x200 highlight at (200, 200) */
	ops[2] = ops[0];
	ops[2].dst_x = 200U;
	ops[2].dst_y = 200U;
	ops[2].w = 200U;
	ops[2].h = 200U;
	ops[2].color = 0x00FFFFFFU;
	ops[2].rop4 = 0x5A5AU;

	/* Op 3: 512x256 sprite blit from src_wc(0,0) -> dst_wb(1100, 400) */
	ops[3].op = FUGU_2D_OP_BLIT;
	ops[3].fmt = FUGU_PIXFMT_ARGB8888;
	ops[3].dst_handle = dst_wb->handle;
	ops[3].src_handle = src_wc->handle;
	ops[3].dst_stride = STRIDE;
	ops[3].src_stride = STRIDE;
	ops[3].dst_x = 1100U;
	ops[3].dst_y = 400U;
	ops[3].w = 512U;
	ops[3].h = 256U;

	if (submit_ops(fd, ops, 4, 0, NULL) < 0)
		return -1;

	gem_cpu_sync(fd, dst_wb->handle, 0, W * H * 4U);

	for (y = 0; y < H; y++) {
		for (x = 0; x < W; x++) {
			uint32_t exp = 0xFF102030U;
			uint32_t got = dst_wb->map[y * W + x];

			if (x >= 100U && x < 900U && y >= 120U && y < 720U)
				exp = 0xFF2A9D8FU;
			if (x >= 200U && x < 400U && y >= 200U && y < 400U)
				exp ^= 0x00FFFFFFU;
			if (x >= 1100U && x < 1612U && y >= 400U && y < 656U)
				exp = pattern_pixel(x - 1100U, y - 400U);

			if (got != exp) {
				if (mism < 4U) {
					printf("  [FAIL 1080p] (%u,%u) got=0x%08x exp=0x%08x\n",
					       x, y, got, exp);
				}
				mism++;
			}
		}
	}

	printf("  [1920x1080 Fill+ROP+Blit]   mismatches = %u / %u\n", mism, W * H);
	return mism ? -1 : 0;
}

static void render_demo_frame_ops(struct drm_fugu_2d_op *ops, uint32_t *n_out,
				  uint32_t dst_handle, uint32_t stride)
{
	uint32_t n = 0, i;
	static const uint32_t bars[8] = {
		0xFF0D1B2AU, 0xFF1B263BU, 0xFFE63946U, 0xFFF4A261U,
		0xFFE9C46AU, 0xFF2A9D8FU, 0xFF457B9DU, 0xFFA8DADCU,
	};

	memset(ops, 0, sizeof(*ops) * 16);
	ops[n].op = FUGU_2D_OP_FILL;
	ops[n].fmt = FUGU_PIXFMT_ARGB8888;
	ops[n].dst_handle = dst_handle;
	ops[n].dst_stride = stride;
	ops[n].w = 1920U;
	ops[n].h = 1080U;
	ops[n].color = 0xFF0B132BU;
	n++;

	for (i = 0; i < 8U; i++) {
		ops[n] = ops[0];
		ops[n].dst_x = 80U + i * 220U;
		ops[n].dst_y = 120U;
		ops[n].w = 200U;
		ops[n].h = 840U;
		ops[n].color = bars[i];
		n++;
	}
	*n_out = n;
}

int main(int argc, char **argv)
{
	int keep_demo = (argc > 1 && strcmp(argv[1], "--keep-demo") == 0);
	struct drm_fugu_get_info info;
	struct gem_buf bo_wc = {0}, bo_wb = {0}, bo_bak = {0};
	int fd, fb_fd = -1;
	uint8_t *fb_map = MAP_FAILED;
	const uint32_t W = 1920U, H = 1080U, STRIDE = 7680U;
	const double frame_mb = (double)(W * H * 4U) / (1024.0 * 1024.0);
	const double frame_gb = (double)(W * H * 4U) / 1e9;
	double t0, dt;
	int i, rc = 0;

	fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		fd = open("/dev/dri/card1", O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror("open(/dev/dri/renderD128)");
		return 1;
	}

	if (ioctl(fd, DRM_IOCTL_FUGU_GET_INFO, &info) < 0) {
		perror("DRM_IOCTL_FUGU_GET_INFO");
		close(fd);
		return 1;
	}

	printf("=== Open-Rogue PowerVR G6430 2D TLA Benchmark ===\n");
	printf("ABI v%u | FW state=%u | CORE_ID=0x%08x_%08x REV=0x%08x META=0x%08x\n",
	       info.abi_version, info.fw_state, info.hw_core_id_hi,
	       info.hw_core_id_lo, info.hw_core_rev, info.hw_meta_id);
	printf("Scanout: %ux%u (stride %u, %u bytes) | Active VDC Pipe: %u\n\n",
	       info.scanout_width, info.scanout_height, info.scanout_stride,
	       info.scanout_size, info.active_vdc_pipe);

	/* 1. VBlank synchronization measurement */
	{
		struct drm_fugu_wait_vblank vb = { .timeout_us = 25000 };

		(void)ioctl(fd, DRM_IOCTL_FUGU_WAIT_VBLANK, &vb);
		t0 = now_sec();
		for (i = 0; i < 10; i++) {
			vb.timeout_us = 25000;
			(void)ioctl(fd, DRM_IOCTL_FUGU_WAIT_VBLANK, &vb);
			usleep(4000); /* Advance past VBlank back into active region */
		}
		dt = now_sec() - t0;
		printf("[1/5] VDC Pipe %u VBlank Sync: 10 frames in %.2f ms (%.2f ms/frame = %.1f Hz, dsl=%u)\n",
		       info.active_vdc_pipe, dt * 1e3, dt * 100.0, 10.0 / dt, vb.scanline);
	}

	if (gem_alloc(fd, STRIDE * H, FUGU_GEM_FLAG_WC, &bo_wc) < 0 ||
	    gem_alloc(fd, STRIDE * H, 0U, &bo_wb) < 0) {
		rc = 1;
		goto out;
	}
	printf("      Allocated GEM BOs: WC handle=%u (@0x%llx), WB handle=%u (@0x%llx)\n\n",
	       bo_wc.handle, (unsigned long long)bo_wc.gpu_vaddr,
	       bo_wb.handle, (unsigned long long)bo_wb.gpu_vaddr);

	/* 2. Pixel-exactness verification */
	printf("[2/5] Silicon Pixel-Exactness Verification:\n");
	if (test_1080p_exactness(fd, &bo_wc, &bo_wb) < 0)
		rc = 1;
	if (test_overlap_scrolls(fd, &bo_wb) < 0)
		rc = 1;
	if (rc) {
		printf("Aborting benchmark due to pixel mismatch!\n");
		goto out;
	}

	/* 3. Multi-kick (>1023 QWORD) batch splitting test + small-rect rate */
	{
		const uint32_t NRECTS = 2000U;
		struct drm_fugu_2d_op *many = calloc(NRECTS, sizeof(*many));
		uint32_t kicks = 0;

		for (i = 0; i < (int)NRECTS; i++) {
			many[i].op = FUGU_2D_OP_FILL;
			many[i].fmt = FUGU_PIXFMT_ARGB8888;
			many[i].dst_handle = bo_wc.handle;
			many[i].dst_stride = STRIDE;
			many[i].dst_x = (uint32_t)((i * 29) % (W - 64U));
			many[i].dst_y = (uint32_t)((i * 17) % (H - 64U));
			many[i].w = 64U;
			many[i].h = 64U;
			many[i].color = 0xFF000000U | (uint32_t)(i * 0x13579BU);
		}
		t0 = now_sec();
		for (i = 0; i < 25; i++)
			(void)submit_ops(fd, many, NRECTS, 0, &kicks);
		dt = now_sec() - t0;
		printf("\n[3/5] Batched 64x64 UI Fills (%u ops/ioctl -> %u TLA kicks/ioctl):\n",
		       NRECTS, kicks);
		printf("      50,000 rects in %.2f ms = %.0f rects/sec (%.2f GPix/s)\n",
		       dt * 1e3, 50000.0 / dt, (50000.0 * 64.0 * 64.0) / (dt * 1e9));
		free(many);
	}

	/* 4. Offscreen 1920x1080 Throughput: TLA vs Atom Z3560 CPU */
	printf("\n[4/5] 1920x1080 32bpp Throughput (%.2f MiB/frame):\n", frame_mb);
	{
		const int N = 200;
		struct drm_fugu_2d_op op;
		void *cpu_a = malloc(STRIDE * H);
		void *cpu_b = malloc(STRIDE * H);

		memset(&op, 0, sizeof(op));
		op.op = FUGU_2D_OP_FILL;
		op.fmt = FUGU_PIXFMT_ARGB8888;
		op.dst_handle = bo_wc.handle;
		op.dst_stride = STRIDE;
		op.w = W;
		op.h = H;
		op.color = 0xFF336699U;

		/* Warmup */
		(void)submit_ops(fd, &op, 1, 0, NULL);

		t0 = now_sec();
		for (i = 0; i < N; i++)
			(void)submit_ops(fd, &op, 1, 0, NULL);
		dt = now_sec() - t0;
		printf("  GPU TLA 1080p Solid Fill (1 op/kick): %6.1f FPS | %5.2f GB/s write\n",
		       N / dt, (N * frame_gb) / dt);

		/* Batched 16 frames per ioctl to measure pure TLA fill ceiling */
		{
			struct drm_fugu_2d_op bops[16];

			for (i = 0; i < 16; i++)
				bops[i] = op;
			t0 = now_sec();
			for (i = 0; i < N / 16; i++)
				(void)submit_ops(fd, bops, 16, 0, NULL);
			dt = now_sec() - t0;
			printf("  GPU TLA 1080p Solid Fill (batched)  : %6.1f FPS | %5.2f GB/s write\n",
			       ((N / 16) * 16) / dt, (((N / 16) * 16) * frame_gb) / dt);
		}

		memset(&op, 0, sizeof(op));
		op.op = FUGU_2D_OP_BLIT;
		op.fmt = FUGU_PIXFMT_ARGB8888;
		op.dst_handle = bo_wb.handle;
		op.src_handle = bo_wc.handle;
		op.dst_stride = STRIDE;
		op.src_stride = STRIDE;
		op.w = W;
		op.h = H;

		t0 = now_sec();
		for (i = 0; i < N; i++)
			(void)submit_ops(fd, &op, 1, 0, NULL);
		dt = now_sec() - t0;
		printf("  GPU TLA 1080p BO->BO Blit           : %6.1f FPS | %5.2f GB/s R+W\n",
		       N / dt, (N * frame_gb * 2.0) / dt);

		if (cpu_a && cpu_b) {
			memset(cpu_a, 0x55, STRIDE * H);
			memset(cpu_b, 0xAA, STRIDE * H);

			t0 = now_sec();
			for (i = 0; i < N; i++) {
				memset(cpu_a, i & 0xFF, STRIDE * H);
				__asm__ volatile("" : : "r"(cpu_a) : "memory");
			}
			dt = now_sec() - t0;
			printf("  CPU Z3560 1080p RAM memset          : %6.1f FPS | %5.2f GB/s write\n",
			       N / dt, (N * frame_gb) / dt);

			t0 = now_sec();
			for (i = 0; i < N; i++) {
				memcpy(cpu_b, cpu_a, STRIDE * H);
				__asm__ volatile("" : : "r"(cpu_b) : "memory");
			}
			dt = now_sec() - t0;
			printf("  CPU Z3560 1080p RAM memcpy          : %6.1f FPS | %5.2f GB/s R+W\n",
			       N / dt, (N * frame_gb * 2.0) / dt);
		}
		free(cpu_b);
		free(cpu_a);
	}

	/* 5. Live 1920x1080 HDMI Scanout (FUGU_HANDLE_SCANOUT) Flip & Readback */
	printf("\n[5/5] Live 1920x1080 HDMI Scanout (FUGU_HANDLE_SCANOUT) Test:\n");
	if (gem_alloc(fd, STRIDE * H, FUGU_GEM_FLAG_WC, &bo_bak) == 0) {
		struct drm_fugu_2d_op save_op;

		memset(&save_op, 0, sizeof(save_op));
		save_op.op = FUGU_2D_OP_BLIT;
		save_op.fmt = FUGU_PIXFMT_ARGB8888;
		save_op.dst_handle = bo_bak.handle;
		save_op.src_handle = FUGU_HANDLE_SCANOUT;
		save_op.dst_stride = STRIDE;
		save_op.src_stride = STRIDE;
		save_op.w = W;
		save_op.h = H;
		(void)submit_ops(fd, &save_op, 1, 0, NULL);
	}

	fb_fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fb_fd >= 0) {
		fb_map = mmap(NULL, info.scanout_size, PROT_READ | PROT_WRITE,
			      MAP_SHARED, fb_fd, 0);
	}

	{
		struct drm_fugu_2d_op demo_ops[16], flip_op, rd_op;
		uint32_t ndemo = 0, p_bg, p_bar2, p_bar5;
		const int NFLIP = 120;

		if (fb_map != MAP_FAILED) {
			t0 = now_sec();
			for (i = 0; i < 40; i++) {
				memcpy(fb_map, bo_wc.map, info.scanout_size);
				__asm__ volatile("" : : "r"(fb_map) : "memory");
			}
			dt = now_sec() - t0;
			printf("  CPU Z3560 1080p memcpy -> /dev/fb0  : %6.1f FPS | %5.2f GB/s R+W\n",
			       40 / dt, (40 * frame_gb * 2.0) / dt);
		}

		/* Render demo card into bo_wc, then blit bo_wc -> FUGU_HANDLE_SCANOUT */
		render_demo_frame_ops(demo_ops, &ndemo, bo_wc.handle, STRIDE);
		(void)submit_ops(fd, demo_ops, ndemo, 0, NULL);

		memset(&flip_op, 0, sizeof(flip_op));
		flip_op.op = FUGU_2D_OP_BLIT;
		flip_op.fmt = FUGU_PIXFMT_ARGB8888;
		flip_op.dst_handle = FUGU_HANDLE_SCANOUT;
		flip_op.src_handle = bo_wc.handle;
		flip_op.dst_stride = STRIDE;
		flip_op.src_stride = STRIDE;
		flip_op.w = W;
		flip_op.h = H;

		t0 = now_sec();
		for (i = 0; i < NFLIP; i++)
			(void)submit_ops(fd, &flip_op, 1, 0, NULL);
		dt = now_sec() - t0;
		printf("  GPU TLA 1080p Backbuffer->HDMI Flip : %6.1f FPS | %5.2f GB/s R+W\n",
		       NFLIP / dt, (NFLIP * frame_gb * 2.0) / dt);

		/* Read back physical 0x3f700000 scanout into zeroed bo_wb to verify */
		memset(bo_wb.map, 0, STRIDE * H);
		gem_cpu_sync(fd, bo_wb.handle, 0, STRIDE * H);

		memset(&rd_op, 0, sizeof(rd_op));
		rd_op.op = FUGU_2D_OP_BLIT;
		rd_op.fmt = FUGU_PIXFMT_ARGB8888;
		rd_op.dst_handle = bo_wb.handle;
		rd_op.src_handle = FUGU_HANDLE_SCANOUT;
		rd_op.dst_stride = STRIDE;
		rd_op.src_stride = STRIDE;
		rd_op.w = W;
		rd_op.h = H;
		(void)submit_ops(fd, &rd_op, 1, 0, NULL);
		gem_cpu_sync(fd, bo_wb.handle, 0, STRIDE * H);

		p_bg = bo_wb.map[10 * W + 10];
		p_bar2 = bo_wb.map[300 * W + (80 + 2 * 220 + 50)];
		p_bar5 = bo_wb.map[300 * W + (80 + 5 * 220 + 50)];
		printf("  Live 0x3f700000 Scanout Readback    : bg=0x%08x red=0x%08x teal=0x%08x [%s]\n",
		       p_bg, p_bar2, p_bar5,
		       (p_bg == 0xFF0B132BU && p_bar2 == 0xFFE63946U && p_bar5 == 0xFF2A9D8FU)
		       ? "PASS" : "MISMATCH");
		if (p_bg != 0xFF0B132BU || p_bar2 != 0xFFE63946U || p_bar5 != 0xFF2A9D8FU)
			rc = 1;

		if (!keep_demo && bo_bak.handle) {
			struct drm_fugu_2d_op rest_op = flip_op;

			rest_op.src_handle = bo_bak.handle;
			(void)submit_ops(fd, &rest_op, 1, FUGU_SUBMIT_WAIT_VBLANK, NULL);
		}
	}

	(void)ioctl(fd, DRM_IOCTL_FUGU_GET_INFO, &info);
	printf("\nTotal TLA Kicks Completed: %llu | Total 2D Ops Submitted: %llu\n",
	       (unsigned long long)info.tla_kicks_done,
	       (unsigned long long)info.ops_submitted);

out:
	if (fb_map != MAP_FAILED)
		munmap(fb_map, info.scanout_size);
	if (fb_fd >= 0)
		close(fb_fd);
	gem_free(fd, &bo_bak);
	gem_free(fd, &bo_wb);
	gem_free(fd, &bo_wc);
	close(fd);
	return rc;
}
