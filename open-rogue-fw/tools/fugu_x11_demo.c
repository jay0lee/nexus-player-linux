// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_x11_demo.c - Live 60 FPS X11 EXA Hardware 2D Showcase for
 * ASUS/Google Nexus Player (PowerVR G6430 + open-rogue-fw + fugu_drv.so).
 *
 * Exercises every hardware-accelerated path in fugu_drv.so (EXA) + fugu_rgx_drm:
 *   - Offscreen VRAM Pixmap allocation (backbuffer, sprite atlas, glyph atlas,
 *     and self-scrolling marquee strip)
 *   - Batched FUGU_2D_OP_FILL solid fills (animated sine-wave spectrum bars,
 *     starfield, HUD panels)
 *   - Batched FUGU_2D_OP_BLIT offscreen->backbuffer sprite & glyph copies
 *   - Hardware ROP4 GXxor (0x5A5A / 0x6666) sweeping spotlight prisms
 *   - Overlap-safe self-copy horizontal scrolling marquee (XCopyArea on same
 *     offscreen VRAM Pixmap)
 *   - Live telemetry HUD polling DRM_IOCTL_FUGU_GET_INFO, /proc/stat CPU %,
 *     and Intel Moorefield coretemp die temperature
 *   - Optional gentle XWarpPointer orbit (--orbit-cursor) so xeyes tracks live
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <drm/drm.h>
#include "fugu_rgx_drm.h"

#define WIN_W       1180
#define WIN_H       940
#define MARQUEE_H   48
#define NUM_SPRITES 28
#define NUM_STARS   90

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig)
{
	(void)sig;
	g_stop = 1;
}

/* Compact 8x8 ASCII font covering 0x20..0x5F (uppercase + digits + symbols) */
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

static uint32_t hsv_rgb(double h, double s, double v)
{
	double c = v * s;
	double x = c * (1.0 - fabs(fmod(h / 60.0, 2.0) - 1.0));
	double m = v - c;
	double r = 0, g = 0, b = 0;

	h = fmod(h, 360.0);
	if (h < 0)
		h += 360.0;
	if (h < 60)      { r = c; g = x; }
	else if (h < 120){ r = x; g = c; }
	else if (h < 180){ g = c; b = x; }
	else if (h < 240){ g = x; b = c; }
	else if (h < 300){ r = x; b = c; }
	else             { r = c; b = x; }

	return (((uint32_t)((r + m) * 255.0) & 0xFFU) << 16) |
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

/*
 * Pre-renders 64 ASCII glyphs into an offscreen X11 Pixmap (stored in EXA VRAM)
 * in 4 colour rows so every character drawn at runtime is a hardware TLA blit!
 */
static Pixmap build_glyph_atlas(Display *dpy, Window root, GC gc, int depth, int scale)
{
	int gw = 8 * scale;
	int gh = 8 * scale;
	static const uint32_t row_fg[4] = {
		0xF8FAFCU, /* Row 0: Crisp white */
		0x38BDF8U, /* Row 1: Electric cyan */
		0xFBBF24U, /* Row 2: Amber gold */
		0x4ADE80U, /* Row 3: Emerald green */
	};
	static const uint32_t row_bg[4] = {
		0x0B132BU, /* HUD panel navy */
		0x0B132BU,
		0x0B132BU,
		0x091024U, /* Marquee strip dark navy */
	};
	Pixmap pm = XCreatePixmap(dpy, root, (unsigned int)(64 * gw),
				  (unsigned int)(4 * gh), (unsigned int)depth);
	int r, g, y, x;

	for (r = 0; r < 4; r++) {
		XSetForeground(dpy, gc, row_bg[r]);
		XFillRectangle(dpy, pm, gc, 0, r * gh,
			       (unsigned int)(64 * gw), (unsigned int)gh);

		for (g = 0; g < 64; g++) {
			for (y = 0; y < 8; y++) {
				uint8_t bits = font8x8[g][y];

				for (x = 0; x < 8; x++) {
					if (bits & (0x80U >> x)) {
						/* Subtle drop shadow */
						XSetForeground(dpy, gc, 0x020617U);
						XFillRectangle(dpy, pm, gc,
							       g * gw + x * scale + 1,
							       r * gh + y * scale + 1,
							       (unsigned int)scale,
							       (unsigned int)scale);
						XSetForeground(dpy, gc, row_fg[r]);
						XFillRectangle(dpy, pm, gc,
							       g * gw + x * scale,
							       r * gh + y * scale,
							       (unsigned int)scale,
							       (unsigned int)scale);
					}
				}
			}
		}
	}
	return pm;
}

static void blit_text(Display *dpy, Drawable dst, Pixmap atlas, GC gc,
		      int scale, int adv, int color_row, int x, int y,
		      const char *str)
{
	int gw = 8 * scale;
	int gh = 8 * scale;
	int cx = x;

	for (; *str; str++) {
		int idx = glyph_index(*str);

		XCopyArea(dpy, atlas, dst, gc, idx * gw, color_row * gh,
			  (unsigned int)gw, (unsigned int)gh, cx, y);
		cx += adv;
	}
}

/* Pre-renders 8 colourful 72x72 sprite cards into an offscreen EXA VRAM Pixmap */
static Pixmap build_sprite_atlas(Display *dpy, Window root, GC gc, int depth)
{
	const int S = 72;
	Pixmap pm = XCreatePixmap(dpy, root, (unsigned int)(8 * S),
				  (unsigned int)S, (unsigned int)depth);
	int i, y, x;

	for (i = 0; i < 8; i++) {
		uint32_t c1 = hsv_rgb(i * 45.0, 0.85, 0.95);
		uint32_t c2 = hsv_rgb(i * 45.0 + 25.0, 0.90, 0.45);
		int bx = i * S;

		/* Outer border */
		XSetForeground(dpy, gc, 0xF8FAFCU);
		XFillRectangle(dpy, pm, gc, bx, 0, S, S);
		XSetForeground(dpy, gc, 0x0F172AU);
		XFillRectangle(dpy, pm, gc, bx + 2, 2, S - 4, S - 4);

		/* Amiga/demoscene checkered tile interior */
		for (y = 0; y < 4; y++) {
			for (x = 0; x < 4; x++) {
				XSetForeground(dpy, gc, ((x + y) & 1) ? c1 : c2);
				XFillRectangle(dpy, pm, gc,
					       bx + 6 + x * 15, 6 + y * 15, 14, 14);
			}
		}
		/* Specular corner highlight */
		XSetForeground(dpy, gc, 0xFFFFFFU);
		XFillRectangle(dpy, pm, gc, bx + 8, 8, 6, 6);
	}
	return pm;
}

struct sprite {
	double x, y, vx, vy;
	int kind;
};

struct star {
	double x, y, speed;
	int size;
	uint32_t color;
};

int main(int argc, char **argv)
{
	int orbit_cursor = (argc > 1 && strcmp(argv[1], "--orbit-cursor") == 0);
	Display *dpy;
	int scr, depth, drm_fd;
	Window root, win;
	Pixmap backbuf, hud_pm, glyph16, glyph24, sprites_pm, marquee_pm;
	GC gc, xor_gc1, xor_gc2;
	XGCValues gcv;
	XSizeHints sh;
	struct sprite sp[NUM_SPRITES];
	struct star stars[NUM_STARS];
	static const char marquee_msg[] =
		"ASUS/GOOGLE NEXUS PLAYER (FUGU)  ***  MAINLINE LINUX 6.18.67 X86_64 + UBUNTU 26.04 LTS  ***  "
		"100% CLEAN-ROOM OPEN-SOURCE POWERVR G6430 META2 FIRMWARE + ATOMIC KMS + PSB_GTT + 64X64 HW CURSOR + XORG EXA 2D  ***  "
		"60.0 HZ ZERO-COPY VSYNC PAGE-FLIPPING + 262.5 FPS 1080P TLA BLITS  ***  ";
	size_t marquee_idx = 0;
	int marquee_px_rem = 0;

	struct cpu_sample cpu_prev = {0}, cpu_cur = {0};
	double cpu_pct = 0.0, fps_disp = 60.0;
	int temp_c = 0;
	uint64_t kicks_total = 0, ops_total = 0, vbl_total = 0;
	uint64_t kicks_prev = 0, ops_prev = 0, vbl_prev = 0;
	uint64_t kicks_rate = 0, ops_rate = 0, vbl_rate = 0;

	double t_prev, t_stat;
	unsigned int frames_since_stat = 0;
	uint64_t frame_no = 0;
	int i;

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);

	dpy = XOpenDisplay(NULL);
	if (!dpy) {
		fprintf(stderr, "fugu_x11_demo: cannot open DISPLAY\n");
		return 1;
	}

	scr = DefaultScreen(dpy);
	root = RootWindow(dpy, scr);
	depth = DefaultDepth(dpy, scr);

	win = XCreateSimpleWindow(dpy, root, 24, 52, WIN_W, WIN_H, 2,
				  0x38BDF8U, 0x050816U);
	memset(&sh, 0, sizeof(sh));
	sh.flags = USPosition | USSize;
	sh.x = 24;
	sh.y = 52;
	sh.width = WIN_W;
	sh.height = WIN_H;
	XSetWMNormalHints(dpy, win, &sh);
	XStoreName(dpy, win,
		   "Open-Rogue PowerVR G6430 (BVNC 1.72.4.12) - Live Hardware 2D TLA Showcase");
	XMapWindow(dpy, win);

	gc = XCreateGC(dpy, win, 0, NULL);
	XSetGraphicsExposures(dpy, gc, False);
	gcv.function = GXxor;
	gcv.foreground = 0x001B4332U;
	xor_gc1 = XCreateGC(dpy, win, GCFunction | GCForeground, &gcv);
	gcv.foreground = 0x003B1C32U;
	xor_gc2 = XCreateGC(dpy, win, GCFunction | GCForeground, &gcv);

	backbuf = XCreatePixmap(dpy, win, WIN_W, WIN_H, (unsigned int)depth);
	hud_pm = XCreatePixmap(dpy, win, WIN_W, 172, (unsigned int)depth);
	glyph16 = build_glyph_atlas(dpy, win, gc, depth, 2);
	glyph24 = build_glyph_atlas(dpy, win, gc, depth, 3);
	sprites_pm = build_sprite_atlas(dpy, win, gc, depth);
	marquee_pm = XCreatePixmap(dpy, win, WIN_W + 32, MARQUEE_H, (unsigned int)depth);

	XSetForeground(dpy, gc, 0x091024U);
	XFillRectangle(dpy, marquee_pm, gc, 0, 0, WIN_W + 32, MARQUEE_H);

	for (i = 0; i < NUM_SPRITES; i++) {
		sp[i].x = 40.0 + (i * 39) % (WIN_W - 140);
		sp[i].y = 190.0 + (i * 53) % (WIN_H - 320);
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
		stars[i].color = (layer == 3) ? 0xE2E8F0U :
				 (layer == 2) ? 0x64748BU : 0x334155U;
	}

	drm_fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
	if (drm_fd < 0)
		drm_fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	if (drm_fd >= 0) {
		struct drm_fugu_get_info inf;

		if (ioctl(drm_fd, DRM_IOCTL_FUGU_GET_INFO, &inf) == 0) {
			kicks_total = kicks_prev = inf.tla_kicks_done;
			ops_total = ops_prev = inf.ops_submitted;
			vbl_total = vbl_prev = inf.vblank_irqs;
		}
	}
	read_cpu_sample(&cpu_prev);
	temp_c = read_cpu_temp_c();

	t_prev = t_stat = now_sec();

	while (!g_stop) {
		double t = now_sec();
		double phase = (double)frame_no * 0.045;
		const int play_top = 172;
		const int play_bot = WIN_H - MARQUEE_H - 6;

		/* 1. Clear playfield via hardware TLA solid fill */
		XSetForeground(dpy, gc, 0x060B19U);
		XFillRectangle(dpy, backbuf, gc, 0, play_top,
			       WIN_W, (unsigned int)(play_bot - play_top));

		/* 2. Animated 48-bar rainbow spectrum background */
		for (i = 0; i < 48; i++) {
			double s1 = sin(phase * 1.4 + i * 0.22);
			double s2 = cos(phase * 0.8 - i * 0.13);
			int bh = 70 + (int)((s1 * 0.5 + s2 * 0.5 + 1.0) * 145.0);
			int bx = 14 + i * 24;
			int by = play_bot - bh;

			XSetForeground(dpy, gc, hsv_rgb(fmod(i * 7.5 + frame_no * 1.8, 360.0), 0.75, 0.38));
			XFillRectangle(dpy, backbuf, gc, bx, by, 20, (unsigned int)bh);
			XSetForeground(dpy, gc, hsv_rgb(fmod(i * 7.5 + frame_no * 1.8, 360.0), 0.85, 0.92));
			XFillRectangle(dpy, backbuf, gc, bx, by, 20, 5);
		}

		/* 3. Parallax starfield (batched TLA fills) */
		for (i = 0; i < NUM_STARS; i++) {
			stars[i].x -= stars[i].speed;
			if (stars[i].x < 0)
				stars[i].x += WIN_W;
			XSetForeground(dpy, gc, stars[i].color);
			XFillRectangle(dpy, backbuf, gc,
				       (int)stars[i].x, (int)stars[i].y,
				       (unsigned int)stars[i].size,
				       (unsigned int)stars[i].size);
		}

		/* 4. Bouncing 72x72 offscreen-VRAM sprites (TLA Copy blits) */
		for (i = 0; i < NUM_SPRITES; i++) {
			sp[i].x += sp[i].vx;
			sp[i].y += sp[i].vy;
			if (sp[i].x < 8.0) {
				sp[i].x = 8.0;
				sp[i].vx = -sp[i].vx;
			} else if (sp[i].x > WIN_W - 80.0) {
				sp[i].x = WIN_W - 80.0;
				sp[i].vx = -sp[i].vx;
			}
			if (sp[i].y < play_top + 8.0) {
				sp[i].y = play_top + 8.0;
				sp[i].vy = -sp[i].vy;
			} else if (sp[i].y > play_bot - 80.0) {
				sp[i].y = play_bot - 80.0;
				sp[i].vy = -sp[i].vy;
			}

			XCopyArea(dpy, sprites_pm, backbuf, gc,
				  sp[i].kind * 72, 0, 72, 72,
				  (int)sp[i].x, (int)sp[i].y);
		}

		/* 5. Two sweeping hardware ROP4 GXxor (0x5A5A) prism beams */
		{
			int beam1_x = (int)((WIN_W - 180) * (0.5 + 0.5 * sin(phase * 0.75)));
			int beam2_y = play_top + 20 +
				      (int)((play_bot - play_top - 130) * (0.5 + 0.5 * cos(phase * 0.95)));

			XFillRectangle(dpy, backbuf, xor_gc1,
				       beam1_x, play_top, 180,
				       (unsigned int)(play_bot - play_top));
			XFillRectangle(dpy, backbuf, xor_gc2,
				       0, beam2_y, WIN_W, 96);
		}

		/* 6. Overlap-safe self-copy scrolling marquee (XCopyArea on marquee_pm) */
		XCopyArea(dpy, marquee_pm, marquee_pm, gc,
			  4, 0, WIN_W + 24, MARQUEE_H, 0, 0);
		marquee_px_rem -= 4;
		if (marquee_px_rem <= 0) {
			char ch[2] = { marquee_msg[marquee_idx], '\0' };

			marquee_idx = (marquee_idx + 1U) % (sizeof(marquee_msg) - 1U);
			XSetForeground(dpy, gc, 0x091024U);
			XFillRectangle(dpy, marquee_pm, gc, WIN_W, 0, 32, MARQUEE_H);
			blit_text(dpy, marquee_pm, glyph24, gc, 3, 24, 3, WIN_W, 12, ch);
			marquee_px_rem = 24;
		}
		XSetForeground(dpy, gc, 0x38BDF8U);
		XFillRectangle(dpy, backbuf, gc, 0, play_bot, WIN_W, 3);
		XCopyArea(dpy, marquee_pm, backbuf, gc,
			  0, 0, WIN_W, MARQUEE_H, 0, play_bot + 3);

		/* 7. Refresh cached HUD pixmap on first frame or stat update, then 1 TLA blit */
		if (frame_no == 0 || frames_since_stat == 0) {
			char line1[96], line2[96], line3[96];

			XSetForeground(dpy, gc, 0x0B132BU);
			XFillRectangle(dpy, hud_pm, gc, 0, 0, WIN_W, play_top - 3);
			XSetForeground(dpy, gc, 0x38BDF8U);
			XFillRectangle(dpy, hud_pm, gc, 0, play_top - 3, WIN_W, 3);

			blit_text(dpy, hud_pm, glyph24, gc, 3, 24, 1, 20, 16,
				  "OPEN-ROGUE POWERVR G6430  2D TLA LIVE DEMO");

			snprintf(line1, sizeof(line1),
				 "FPS: %5.1f  |  TLA KICKS: %-8llu (%4llu/S)  |  VBLANK IRQ: %llu/S",
				 fps_disp,
				 (unsigned long long)kicks_total,
				 (unsigned long long)kicks_rate,
				 (unsigned long long)vbl_rate);
			snprintf(line2, sizeof(line2),
				 "2D OPS/SEC: %-7llu  |  Z3560 CPU: %4.1f%%  |  DIE TEMP: %2d C",
				 (unsigned long long)ops_rate, cpu_pct, temp_c);
			snprintf(line3, sizeof(line3),
				 "STACK: LINUX 6.18 KMS + PSB_GTT + 64X64 HW CURSOR + OPEN-ROGUE-FW");

			blit_text(dpy, hud_pm, glyph16, gc, 2, 15, 2, 20, 58, line1);
			blit_text(dpy, hud_pm, glyph16, gc, 2, 15, 0, 20, 90, line2);
			blit_text(dpy, hud_pm, glyph16, gc, 2, 15, 1, 20, 124, line3);
		}
		XCopyArea(dpy, hud_pm, backbuf, gc, 0, 0, WIN_W, play_top, 0, 0);

		/* 8. Present offscreen backbuffer -> X11 window (TLA VRAM->Screen Copy) */
		XCopyArea(dpy, backbuf, win, gc, 0, 0, WIN_W, WIN_H, 0, 0);

		/* Smooth 60 Hz figure-8 HW cursor orbit over right pane so xeyes tracks live */
		if (orbit_cursor) {
			int cx = 1540 + (int)(280.0 * sin(phase * 0.55));
			int cy = 540 + (int)(380.0 * sin(phase * 1.10));

			XWarpPointer(dpy, None, root, 0, 0, 0, 0, cx, cy);
		}

		XSync(dpy, True);

		frames_since_stat++;
		frame_no++;

		/* Update telemetry every ~0.35s */
		t = now_sec();
		if (t - t_stat >= 0.35) {
			double dt_s = t - t_stat;

			fps_disp = (double)frames_since_stat / dt_s;
			frames_since_stat = 0;

			if (drm_fd >= 0) {
				struct drm_fugu_get_info inf;

				if (ioctl(drm_fd, DRM_IOCTL_FUGU_GET_INFO, &inf) == 0) {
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

		/*
		 * When KMS VSync page-flipping is active, Xorg's BlockHandler
		 * naturally paces us to exact 60.00 Hz hardware VBlank (~16.67 ms).
		 * Only sleep if VSync is disabled (elapsed < 10 ms).
		 */
		{
			double elapsed = now_sec() - t_prev;

			if (elapsed < 0.010) {
				useconds_t slp = (useconds_t)((0.0162 - elapsed) * 1e6);

				if (slp > 500)
					usleep(slp);
			}
			t_prev = now_sec();
		}
	}

	if (drm_fd >= 0)
		close(drm_fd);
	XFreePixmap(dpy, marquee_pm);
	XFreePixmap(dpy, sprites_pm);
	XFreePixmap(dpy, glyph24);
	XFreePixmap(dpy, glyph16);
	XFreePixmap(dpy, hud_pm);
	XFreePixmap(dpy, backbuf);
	XFreeGC(dpy, xor_gc2);
	XFreeGC(dpy, xor_gc1);
	XFreeGC(dpy, gc);
	XDestroyWindow(dpy, win);
	XCloseDisplay(dpy);
	return 0;
}
