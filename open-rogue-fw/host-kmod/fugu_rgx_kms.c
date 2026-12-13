// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_rgx_kms.c - Mainline Linux 6.18+ Atomic KMS, Intel Moorefield PSB_GTT,
 * Hardware 64x64 Cursor Plane, and VBlank IRQ support for Nexus Player (fugu).
 */

#include <linux/cacheflush.h>
#include <linux/delay.h>
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/pci.h>

#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_crtc_helper.h>
#include <drm/drm_edid.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_mode_config.h>
#include <drm/drm_plane_helper.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_vblank.h>
#include <media/cec-notifier.h>

#include "fugu_rgx_drv.h"

/*
 * 1. Intel Moorefield PSB_GTT Display MMU Management
 */
int fugu_gtt_init(struct fugu_rgx_device *fdev)
{
	u32 bsm = 0, bgsm = 0, scratch_pte, i;

	pci_read_config_dword(fdev->pdev, MRFLD_PCI_BSM, &bsm);
	pci_read_config_dword(fdev->pdev, MRFLD_PCI_BGSM, &bgsm);

	fdev->stolen_base = bsm & PAGE_MASK;
	fdev->gtt_phys_base = bgsm & PAGE_MASK;

	if (!fdev->stolen_base)
		fdev->stolen_base = 0x3f700000ULL;
	if (!fdev->gtt_phys_base || fdev->gtt_phys_base <= fdev->stolen_base)
		fdev->gtt_phys_base = 0x3ff80000ULL;

	fdev->stolen_size = fdev->gtt_phys_base - fdev->stolen_base - PAGE_SIZE;

	fdev->gtt_scratch_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	if (!fdev->gtt_scratch_page)
		return -ENOMEM;

	/* Map first 128 MiB of GTT (32,768 PTEs = 128 KiB MMIO table) */
	fdev->gtt_map = ioremap(fdev->gtt_phys_base, FUGU_HEAP_PAGES * sizeof(u32));
	if (!fdev->gtt_map) {
		__free_page(fdev->gtt_scratch_page);
		fdev->gtt_scratch_page = NULL;
		return -ENOMEM;
	}

	/*
	 * Preserve GTT entries [0 .. FUGU_DYN_HEAP_START_PAGE - 1] untouched so
	 * the live 1920x1080 boot scanout at GTT offset 0 never flickers.
	 * Point dynamic GTT entries [2560 .. 32767] at the valid scratch page.
	 */
	scratch_pte = ((u32)page_to_pfn(fdev->gtt_scratch_page) << PAGE_SHIFT) |
		      PSB_PTE_VALID;
	for (i = FUGU_DYN_HEAP_START_PAGE; i < FUGU_HEAP_PAGES; i++)
		iowrite32(scratch_pte, fdev->gtt_map + i);
	(void)ioread32(fdev->gtt_map + FUGU_HEAP_PAGES - 1U);

	return 0;
}

void fugu_gtt_fini(struct fugu_rgx_device *fdev)
{
	if (fdev->gtt_map) {
		fugu_gtt_unmap_pages_locked(fdev, FUGU_DYN_HEAP_START_PAGE,
					    FUGU_HEAP_PAGES - FUGU_DYN_HEAP_START_PAGE);
		iounmap(fdev->gtt_map);
		fdev->gtt_map = NULL;
	}
	if (fdev->gtt_scratch_page) {
		__free_page(fdev->gtt_scratch_page);
		fdev->gtt_scratch_page = NULL;
	}
}

void fugu_gtt_map_pages_locked(struct fugu_rgx_device *fdev, u32 start_page,
			       struct page **pages, u32 npages)
{
	u32 i;

	if (!fdev->gtt_map || !npages)
		return;
	for (i = 0; i < npages && (start_page + i) < FUGU_HEAP_PAGES; i++) {
		u32 pfn = (u32)page_to_pfn(pages[i]);

		iowrite32((pfn << PAGE_SHIFT) | PSB_PTE_VALID,
			  fdev->gtt_map + start_page + i);
	}
	(void)ioread32(fdev->gtt_map + start_page + npages - 1U);
}

void fugu_gtt_unmap_pages_locked(struct fugu_rgx_device *fdev, u32 start_page,
				 u32 npages)
{
	u32 scratch_pte, i;

	if (!fdev->gtt_map || !fdev->gtt_scratch_page || !npages)
		return;
	scratch_pte = ((u32)page_to_pfn(fdev->gtt_scratch_page) << PAGE_SHIFT) |
		      PSB_PTE_VALID;
	for (i = 0; i < npages && (start_page + i) < FUGU_HEAP_PAGES; i++)
		iowrite32(scratch_pte, fdev->gtt_map + start_page + i);
	(void)ioread32(fdev->gtt_map + start_page + min_t(u32, npages, 1U) - 1U);
}

/*
 * 2. VBlank Delivery, PCI MSI Interrupt Handler & Scanline Timer Safety Net
 */
static u32 fugu_pipe_vdc_irq_bit(u32 pipe)
{
	switch (pipe) {
	case 0:
		return MRFLD_VDC_PIPEA_IRQ;
	case 1:
		return MRFLD_VDC_PIPEB_IRQ;
	default:
		return MRFLD_VDC_PIPEC_IRQ;
	}
}

static void fugu_deliver_vblank_event(struct fugu_rgx_device *fdev)
{
	unsigned long flags;
	bool need_put = false;

	drm_crtc_handle_vblank(&fdev->crtc);

	spin_lock_irqsave(&fdev->drm.event_lock, flags);
	if (fdev->pending_vblank_event) {
		drm_crtc_send_vblank_event(&fdev->crtc, fdev->pending_vblank_event);
		fdev->pending_vblank_event = NULL;
		need_put = true;
	}
	spin_unlock_irqrestore(&fdev->drm.event_lock, flags);

	if (need_put)
		drm_crtc_vblank_put(&fdev->crtc);
}

static irqreturn_t fugu_rgx_irq_handler(int irq, void *arg)
{
	struct fugu_rgx_device *fdev = arg;
	u32 vdc_stat, pipe_bit, aud_stat = 0;
	bool vbl_fired = false;
	unsigned long flags;

	(void)irq;
	spin_lock_irqsave(&fdev->irq_lock, flags);

	vdc_stat = readl(fdev->vdc + PSB_INT_IDENTITY_R);
	if (!vdc_stat) {
		spin_unlock_irqrestore(&fdev->irq_lock, flags);
		return IRQ_NONE;
	}

	pipe_bit = fugu_pipe_vdc_irq_bit(fdev->active_vdc_pipe);
	if ((vdc_stat & pipe_bit) && fdev->active_vdc_pipe <= 2U) {
		u32 stat_reg = MRFLD_PIPE_BASE(fdev->active_vdc_pipe) + MRFLD_PIPE_STAT_OFF;
		u32 pstat = readl(fdev->vdc + stat_reg);

		/* Acknowledge W1C status bits in [15:0] while keeping [31:16] enables */
		writel(pstat, fdev->vdc + stat_reg);
		(void)readl(fdev->vdc + stat_reg);

		if (pstat & MRFLD_PIPE_VBLANK_STATUS)
			vbl_fired = true;
		aud_stat = pstat & (MRFLD_PIPE_AUDIO_BUFDONE_STATUS |
				    MRFLD_PIPE_AUDIO_UNDERRUN_STATUS);
	}

	if (vdc_stat & PSB_IRQ_RGX_FLAG)
		writel(0U, fdev->rgx + 0x0A18U); /* RGX_CR_META_SP_MSLVIRQSTATUS */

	writel(vdc_stat, fdev->vdc + PSB_INT_IDENTITY_R);
	(void)readl(fdev->vdc + PSB_INT_IDENTITY_R);

	spin_unlock_irqrestore(&fdev->irq_lock, flags);

	if (vbl_fired) {
		atomic_inc(&fdev->vblank_irqs);
		fugu_deliver_vblank_event(fdev);
	}
	if (aud_stat)
		fugu_hdmi_audio_irq(fdev, aud_stat);

	return IRQ_HANDLED;
}

/*
 * Automatic fallback timer: if PCI MSI delivers hardware VBlank interrupts
 * (atomic_read(&vblank_irqs) > 0), this timer immediately stops itself and
 * incurs zero runtime overhead. If platform routing ever masks MSI, it steps
 * in at 60 Hz synchronized to PIPEBDSL so atomic commits never stall.
 */
static enum hrtimer_restart fugu_vblank_fallback_fn(struct hrtimer *timer)
{
	struct fugu_rgx_device *fdev =
		container_of(timer, struct fugu_rgx_device, vblank_fallback_timer);

	if (!READ_ONCE(fdev->vblank_enabled))
		return HRTIMER_NORESTART;

	if (atomic_read(&fdev->vblank_irqs) > 0)
		return HRTIMER_NORESTART;

	fugu_deliver_vblank_event(fdev);
	hrtimer_forward_now(timer, ns_to_ktime(16666667ULL));
	return HRTIMER_RESTART;
}

static int fugu_crtc_enable_vblank(struct drm_crtc *crtc)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(crtc->dev);
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;
	u32 stat_reg = MRFLD_PIPE_BASE(pipe) + MRFLD_PIPE_STAT_OFF;
	u32 pipe_bit = fugu_pipe_vdc_irq_bit(pipe);
	unsigned long flags;
	u32 pstat;

	spin_lock_irqsave(&fdev->irq_lock, flags);
	fdev->vblank_enabled = true;

	pstat = readl(fdev->vdc + stat_reg) & 0xFFFF0000U;
	pstat |= MRFLD_PIPE_VBLANK_ENABLE | MRFLD_PIPE_VBLANK_STATUS;
	writel(pstat, fdev->vdc + stat_reg);
	(void)readl(fdev->vdc + stat_reg);

	fdev->vdc_irq_mask |= pipe_bit;
	writel(~fdev->vdc_irq_mask, fdev->vdc + PSB_INT_MASK_R);
	writel(fdev->vdc_irq_mask, fdev->vdc + PSB_INT_ENABLE_R);
	(void)readl(fdev->vdc + PSB_INT_ENABLE_R);
	spin_unlock_irqrestore(&fdev->irq_lock, flags);

	if (atomic_read(&fdev->vblank_irqs) == 0)
		hrtimer_start(&fdev->vblank_fallback_timer,
			      ns_to_ktime(18000000ULL), HRTIMER_MODE_REL);

	return 0;
}

static void fugu_crtc_disable_vblank(struct drm_crtc *crtc)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(crtc->dev);
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;
	u32 stat_reg = MRFLD_PIPE_BASE(pipe) + MRFLD_PIPE_STAT_OFF;
	u32 pipe_bit = fugu_pipe_vdc_irq_bit(pipe);
	unsigned long flags;
	u32 pstat;

	spin_lock_irqsave(&fdev->irq_lock, flags);
	fdev->vblank_enabled = false;

	pstat = readl(fdev->vdc + stat_reg) & 0xFFFF0000U;
	pstat &= ~MRFLD_PIPE_VBLANK_ENABLE;
	writel(pstat, fdev->vdc + stat_reg);

	if (!fdev->audio_irq_enabled)
		fdev->vdc_irq_mask &= ~pipe_bit;
	writel(~fdev->vdc_irq_mask, fdev->vdc + PSB_INT_MASK_R);
	writel(fdev->vdc_irq_mask, fdev->vdc + PSB_INT_ENABLE_R);
	(void)readl(fdev->vdc + PSB_INT_ENABLE_R);
	spin_unlock_irqrestore(&fdev->irq_lock, flags);
}

void fugu_kms_set_audio_irq(struct fugu_rgx_device *fdev, bool enable)
{
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;
	u32 stat_reg = MRFLD_PIPE_BASE(pipe) + MRFLD_PIPE_STAT_OFF;
	u32 pipe_bit = fugu_pipe_vdc_irq_bit(pipe);
	unsigned long flags;
	u32 pstat;

	if (!fdev->vdc)
		return;

	spin_lock_irqsave(&fdev->irq_lock, flags);
	fdev->audio_irq_enabled = enable;

	pstat = readl(fdev->vdc + stat_reg) & 0xFFFF0000U;
	if (enable) {
		pstat |= MRFLD_PIPE_AUDIO_BUFDONE_ENABLE |
			 MRFLD_PIPE_AUDIO_UNDERRUN_ENABLE |
			 MRFLD_PIPE_AUDIO_BUFDONE_STATUS |
			 MRFLD_PIPE_AUDIO_UNDERRUN_STATUS;
		fdev->vdc_irq_mask |= pipe_bit;
	} else {
		pstat &= ~(MRFLD_PIPE_AUDIO_BUFDONE_ENABLE |
			   MRFLD_PIPE_AUDIO_UNDERRUN_ENABLE);
		if (!fdev->vblank_enabled)
			fdev->vdc_irq_mask &= ~pipe_bit;
	}
	writel(pstat, fdev->vdc + stat_reg);
	writel(~fdev->vdc_irq_mask, fdev->vdc + PSB_INT_MASK_R);
	writel(fdev->vdc_irq_mask, fdev->vdc + PSB_INT_ENABLE_R);
	(void)readl(fdev->vdc + PSB_INT_ENABLE_R);
	spin_unlock_irqrestore(&fdev->irq_lock, flags);
}

/*
 * 3. Atomic Primary Plane & Hardware 64x64 Cursor Plane
 */
static const u32 fugu_primary_formats[] = {
	DRM_FORMAT_XRGB8888,
	DRM_FORMAT_ARGB8888,
	DRM_FORMAT_RGB565,
};

static const u32 fugu_cursor_formats[] = {
	DRM_FORMAT_ARGB8888,
};

static const struct drm_plane_funcs fugu_plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	.reset = drm_atomic_helper_plane_reset,
	.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

static int fugu_primary_atomic_check(struct drm_plane *plane,
				     struct drm_atomic_state *state)
{
	struct drm_plane_state *new_state = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *crtc_state;

	if (!new_state->crtc || !new_state->fb)
		return 0;
	if (new_state->fb->pitches[0] & 63U)
		return -EINVAL;

	crtc_state = drm_atomic_get_new_crtc_state(state, new_state->crtc);
	if (!crtc_state)
		return -EINVAL;

	return drm_atomic_helper_check_plane_state(new_state, crtc_state,
						   DRM_PLANE_NO_SCALING,
						   DRM_PLANE_NO_SCALING,
						   false, true);
}

static void fugu_primary_atomic_update(struct drm_plane *plane,
				       struct drm_atomic_state *state)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(plane->dev);
	struct drm_plane_state *new_state = drm_atomic_get_new_plane_state(state, plane);
	struct drm_framebuffer *fb = new_state->fb;
	struct fugu_gem_object *fbo;
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;
	u32 base = MRFLD_PIPE_BASE(pipe);
	u32 src_x, src_y, w, h, cpp, linoff, cntr;

	if (!fb || !new_state->visible)
		return;

	fbo = to_fugu_gem_obj(fb->obj[0]);
	cpp = fb->format->cpp[0];
	src_x = new_state->src.x1 >> 16;
	src_y = new_state->src.y1 >> 16;
	w = drm_rect_width(&new_state->dst);
	h = drm_rect_height(&new_state->dst);
	if (!w || !h)
		return;

	linoff = fb->offsets[0] + src_y * fb->pitches[0] + src_x * cpp;

	cntr = MRFLD_DISPPLANE_ENABLE | ((pipe & 3U) << 24);
	switch (fb->format->format) {
	case DRM_FORMAT_RGB565:
		cntr |= MRFLD_DISPPLANE_RGB565;
		break;
	case DRM_FORMAT_ARGB8888:
		cntr |= MRFLD_DISPPLANE_BGRA888;
		break;
	case DRM_FORMAT_XRGB8888:
	default:
		cntr |= MRFLD_DISPPLANE_BGRX888;
		break;
	}

	writel(0U, fdev->vdc + base + MRFLD_DSP_POS_OFF);
	writel(((h - 1U) << 16) | (w - 1U), fdev->vdc + base + MRFLD_DSP_SIZE_OFF);
	writel(fb->pitches[0], fdev->vdc + base + MRFLD_DSP_STRIDE_OFF);
	writel(cntr, fdev->vdc + base + MRFLD_DSP_CNTR_OFF);
	writel(linoff, fdev->vdc + base + MRFLD_DSP_LINOFF_OFF);
	writel(0U, fdev->vdc + base + MRFLD_DSP_TILEOFF_OFF);
	/* Writing DSPxSURF latches all primary plane registers at next VBlank */
	writel(fbo->gtt_offset, fdev->vdc + base + MRFLD_DSP_SURF_OFF);
	(void)readl(fdev->vdc + base + MRFLD_DSP_SURF_OFF);

	WRITE_ONCE(fdev->active_scanout_gpu_va, fbo->gpu_vaddr + linoff);
	WRITE_ONCE(fdev->active_scanout_size, fbo->base.base.size - min_t(u64, linoff, fbo->base.base.size));
}

static void fugu_primary_atomic_disable(struct drm_plane *plane,
					struct drm_atomic_state *state)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(plane->dev);
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;
	u32 base = MRFLD_PIPE_BASE(pipe);
	u32 cntr;

	(void)state;
	cntr = readl(fdev->vdc + base + MRFLD_DSP_CNTR_OFF);
	writel(cntr & ~MRFLD_DISPPLANE_ENABLE, fdev->vdc + base + MRFLD_DSP_CNTR_OFF);
	writel(readl(fdev->vdc + base + MRFLD_DSP_SURF_OFF),
	       fdev->vdc + base + MRFLD_DSP_SURF_OFF);
}

static const struct drm_plane_helper_funcs fugu_primary_helper_funcs = {
	.atomic_check = fugu_primary_atomic_check,
	.atomic_update = fugu_primary_atomic_update,
	.atomic_disable = fugu_primary_atomic_disable,
};

static int fugu_cursor_atomic_check(struct drm_plane *plane,
				    struct drm_atomic_state *state)
{
	struct drm_plane_state *new_state = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc_state *crtc_state;

	if (!new_state->crtc || !new_state->fb)
		return 0;
	if (new_state->fb->width != 64U || new_state->fb->height != 64U)
		return -EINVAL;

	crtc_state = drm_atomic_get_new_crtc_state(state, new_state->crtc);
	if (!crtc_state)
		return -EINVAL;

	return drm_atomic_helper_check_plane_state(new_state, crtc_state,
						   DRM_PLANE_NO_SCALING,
						   DRM_PLANE_NO_SCALING,
						   true, true);
}

static void fugu_cursor_atomic_update(struct drm_plane *plane,
				      struct drm_atomic_state *state)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(plane->dev);
	struct drm_plane_state *new_state = drm_atomic_get_new_plane_state(state, plane);
	struct drm_framebuffer *fb = new_state->fb;
	struct fugu_gem_object *fbo;
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;
	u32 pos = 0, cntr, i;
	int x, y;

	if (!fb || !new_state->visible) {
		writel(MRFLD_CURSOR_MODE_DISABLE, fdev->vdc + MRFLD_CUR_CNTR(pipe));
		writel(0U, fdev->vdc + MRFLD_CUR_BASE(pipe));
		return;
	}

	fbo = to_fugu_gem_obj(fb->obj[0]);
	if (!fbo->base.map_wc) {
		for (i = 0; i < fbo->npages; i++)
			clflush_cache_range(page_address(fbo->base.pages[i]), PAGE_SIZE);
		wmb();
	}

	x = new_state->crtc_x;
	y = new_state->crtc_y;
	if (x < 0) {
		pos |= MRFLD_CURSOR_POS_SIGN;
		x = -x;
	}
	pos |= ((u32)x & MRFLD_CURSOR_POS_MASK);

	if (y < 0) {
		pos |= (MRFLD_CURSOR_POS_SIGN << 16);
		y = -y;
	}
	pos |= (((u32)y & MRFLD_CURSOR_POS_MASK) << 16);

	cntr = ((pipe & 3U) << 28) | MRFLD_CURSOR_MODE_64_ARGB;
	writel(cntr, fdev->vdc + MRFLD_CUR_CNTR(pipe));
	writel(pos, fdev->vdc + MRFLD_CUR_POS(pipe));
	writel(fbo->gtt_offset, fdev->vdc + MRFLD_CUR_BASE(pipe));
	(void)readl(fdev->vdc + MRFLD_CUR_BASE(pipe));
}

static void fugu_cursor_atomic_disable(struct drm_plane *plane,
				       struct drm_atomic_state *state)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(plane->dev);
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;

	(void)state;
	writel(MRFLD_CURSOR_MODE_DISABLE, fdev->vdc + MRFLD_CUR_CNTR(pipe));
	writel(0U, fdev->vdc + MRFLD_CUR_BASE(pipe));
}

static const struct drm_plane_helper_funcs fugu_cursor_helper_funcs = {
	.atomic_check = fugu_cursor_atomic_check,
	.atomic_update = fugu_cursor_atomic_update,
	.atomic_disable = fugu_cursor_atomic_disable,
};

/*
 * 4. Atomic CRTC, TMDS Encoder, and HDMI-A-1 Connector
 */
static const struct drm_crtc_funcs fugu_crtc_funcs = {
	.reset = drm_atomic_helper_crtc_reset,
	.destroy = drm_crtc_cleanup,
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
	.enable_vblank = fugu_crtc_enable_vblank,
	.disable_vblank = fugu_crtc_disable_vblank,
};

static void fugu_crtc_atomic_flush(struct drm_crtc *crtc,
				   struct drm_atomic_state *state)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(crtc->dev);
	struct drm_crtc_state *crtc_state = drm_atomic_get_new_crtc_state(state, crtc);
	struct drm_pending_vblank_event *event;
	unsigned long flags;

	if (!crtc_state || !crtc_state->event)
		return;

	spin_lock_irqsave(&fdev->drm.event_lock, flags);
	event = crtc_state->event;
	crtc_state->event = NULL;

	if (crtc_state->active && drm_crtc_vblank_get(crtc) == 0) {
		if (fdev->pending_vblank_event) {
			drm_crtc_send_vblank_event(crtc, fdev->pending_vblank_event);
			drm_crtc_vblank_put(crtc);
		}
		fdev->pending_vblank_event = event;
	} else {
		drm_crtc_send_vblank_event(crtc, event);
	}
	spin_unlock_irqrestore(&fdev->drm.event_lock, flags);
}

static void fugu_crtc_atomic_enable(struct drm_crtc *crtc,
				    struct drm_atomic_state *state)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(crtc->dev);

	(void)state;
	if (fdev->saved_hdmib) {
		u32 hdmib = fdev->saved_hdmib | MRFLD_HDMIB_ENABLE;

		if (READ_ONCE(fdev->audio_irq_enabled))
			hdmib |= MRFLD_HDMIB_AUDIO_ENABLE;
		writel(hdmib, fdev->vdc + MRFLD_HDMIB);
	}
	drm_crtc_vblank_on(crtc);
}

static void fugu_crtc_atomic_disable(struct drm_crtc *crtc,
				     struct drm_atomic_state *state)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(crtc->dev);
	unsigned long flags;
	bool need_put = false;

	(void)state;
	drm_crtc_vblank_off(crtc);

	spin_lock_irqsave(&fdev->drm.event_lock, flags);
	if (fdev->pending_vblank_event) {
		drm_crtc_send_vblank_event(crtc, fdev->pending_vblank_event);
		fdev->pending_vblank_event = NULL;
		need_put = true;
	}
	if (crtc->state && crtc->state->event) {
		drm_crtc_send_vblank_event(crtc, crtc->state->event);
		crtc->state->event = NULL;
	}
	spin_unlock_irqrestore(&fdev->drm.event_lock, flags);

	if (need_put)
		drm_crtc_vblank_put(crtc);

	/*
	 * Keep MRFLD_HDMIB_ENABLE active so we never drop the bootloader-trained
	 * Moorefield DPIO/HDMI PHY TMDS clock on CRTC transitions or shutdown.
	 */
	if (fdev->saved_hdmib) {
		u32 hdmib = fdev->saved_hdmib | MRFLD_HDMIB_ENABLE;

		if (!READ_ONCE(fdev->audio_irq_enabled))
			hdmib &= ~MRFLD_HDMIB_AUDIO_ENABLE;
		writel(hdmib, fdev->vdc + MRFLD_HDMIB);
	}
}

static const struct drm_crtc_helper_funcs fugu_crtc_helper_funcs = {
	.atomic_flush = fugu_crtc_atomic_flush,
	.atomic_enable = fugu_crtc_atomic_enable,
	.atomic_disable = fugu_crtc_atomic_disable,
};

static const struct drm_encoder_funcs fugu_encoder_funcs = {
	.destroy = drm_encoder_cleanup,
};

static int fugu_connector_get_modes(struct drm_connector *connector)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(connector->dev);
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &fdev->boot_mode);
	if (!mode)
		return 0;

	mode->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);
	return 1;
}

static enum drm_mode_status
fugu_connector_mode_valid(struct drm_connector *connector,
			  const struct drm_display_mode *mode)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(connector->dev);

	if (mode->hdisplay == fdev->boot_mode.hdisplay &&
	    mode->vdisplay == fdev->boot_mode.vdisplay)
		return MODE_OK;
	return MODE_BAD;
}

static const struct drm_connector_helper_funcs fugu_connector_helper_funcs = {
	.get_modes = fugu_connector_get_modes,
	.mode_valid = fugu_connector_mode_valid,
};

static const struct drm_connector_funcs fugu_connector_funcs = {
	.reset = drm_atomic_helper_connector_reset,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static struct drm_framebuffer *
fugu_fb_create(struct drm_device *dev, struct drm_file *file_priv,
	       const struct drm_format_info *info,
	       const struct drm_mode_fb_cmd2 *mode_cmd)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(dev);
	struct drm_framebuffer *fb;
	int ret;

	fb = drm_gem_fb_create(dev, file_priv, info, mode_cmd);
	if (IS_ERR(fb))
		return fb;

	if (fb->obj[0]) {
		ret = fugu_gem_ensure_gtt_mapped(fdev, to_fugu_gem_obj(fb->obj[0]));
		if (ret) {
			drm_framebuffer_put(fb);
			return ERR_PTR(ret);
		}
	}
	return fb;
}

static const struct drm_mode_config_funcs fugu_mode_config_funcs = {
	.fb_create = fugu_fb_create,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

static void fugu_read_boot_timings(struct fugu_rgx_device *fdev)
{
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;
	u32 htot = readl(fdev->vdc + MRFLD_HTOTAL(pipe));
	u32 hsync = readl(fdev->vdc + MRFLD_HSYNC(pipe));
	u32 vtot = readl(fdev->vdc + MRFLD_VTOTAL(pipe));
	u32 vsync = readl(fdev->vdc + MRFLD_VSYNC(pipe));
	struct drm_display_mode *m = &fdev->boot_mode;

	memset(m, 0, sizeof(*m));
	m->hdisplay = (htot & 0x1FFFU) + 1U;
	m->htotal = ((htot >> 16) & 0x1FFFU) + 1U;
	m->hsync_start = (hsync & 0x1FFFU) + 1U;
	m->hsync_end = ((hsync >> 16) & 0x1FFFU) + 1U;

	m->vdisplay = (vtot & 0x1FFFU) + 1U;
	m->vtotal = ((vtot >> 16) & 0x1FFFU) + 1U;
	m->vsync_start = (vsync & 0x1FFFU) + 1U;
	m->vsync_end = ((vsync >> 16) & 0x1FFFU) + 1U;

	/* Fallback to standard CEA-861 1920x1080p60 if pipe wasn't pre-lit */
	if (m->hdisplay < 320 || m->vdisplay < 200 ||
	    m->htotal <= m->hdisplay || m->vtotal <= m->vdisplay) {
		m->hdisplay = 1920;
		m->hsync_start = 2008;
		m->hsync_end = 2052;
		m->htotal = 2200;
		m->vdisplay = 1080;
		m->vsync_start = 1084;
		m->vsync_end = 1089;
		m->vtotal = 1125;
	}

	m->clock = DIV_ROUND_CLOSEST(m->htotal * m->vtotal * 60, 1000);
	m->flags = DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC;
	drm_mode_set_name(m);

	fdev->saved_hdmib = readl(fdev->vdc + MRFLD_HDMIB);
	if (!(fdev->saved_hdmib & MRFLD_HDMIB_ENABLE)) {
		fdev->saved_hdmib |= MRFLD_HDMIB_ENABLE;
		if (pipe == 1U)
			fdev->saved_hdmib |= BIT(30);
	}
}

int fugu_kms_init(struct fugu_rgx_device *fdev)
{
	struct drm_device *drm = &fdev->drm;
	int ret;

	hrtimer_setup(&fdev->vblank_fallback_timer, fugu_vblank_fallback_fn,
		      CLOCK_MONOTONIC, HRTIMER_MODE_REL);

	fugu_read_boot_timings(fdev);

	/* Initialize clean VDC interrupt mask & allocate PCI MSI vector */
	writel(0xFFFFFFFFU, fdev->vdc + PSB_INT_MASK_R);
	writel(0U, fdev->vdc + PSB_INT_ENABLE_R);
	writel(readl(fdev->vdc + PSB_INT_IDENTITY_R), fdev->vdc + PSB_INT_IDENTITY_R);

	ret = pci_alloc_irq_vectors(fdev->pdev, 1, 1, PCI_IRQ_MSI | PCI_IRQ_ALL_TYPES);
	if (ret > 0) {
		fdev->irq = pci_irq_vector(fdev->pdev, 0);
		if (request_irq(fdev->irq, fugu_rgx_irq_handler, IRQF_SHARED,
				DRIVER_NAME, fdev) == 0)
			fdev->irq_registered = true;
		else
			pci_free_irq_vectors(fdev->pdev);
	}

	ret = drmm_mode_config_init(drm);
	if (ret)
		goto err_irq;

	drm->mode_config.min_width = 64;
	drm->mode_config.min_height = 64;
	drm->mode_config.max_width = 4096;
	drm->mode_config.max_height = 4096;
	drm->mode_config.cursor_width = 64;
	drm->mode_config.cursor_height = 64;
	drm->mode_config.preferred_depth = 24;
	drm->mode_config.prefer_shadow = 0;
	drm->mode_config.funcs = &fugu_mode_config_funcs;

	ret = drm_universal_plane_init(drm, &fdev->primary_plane, 0,
				       &fugu_plane_funcs,
				       fugu_primary_formats,
				       ARRAY_SIZE(fugu_primary_formats),
				       NULL, DRM_PLANE_TYPE_PRIMARY, NULL);
	if (ret)
		goto err_irq;
	drm_plane_helper_add(&fdev->primary_plane, &fugu_primary_helper_funcs);

	ret = drm_universal_plane_init(drm, &fdev->cursor_plane, 0,
				       &fugu_plane_funcs,
				       fugu_cursor_formats,
				       ARRAY_SIZE(fugu_cursor_formats),
				       NULL, DRM_PLANE_TYPE_CURSOR, NULL);
	if (ret)
		goto err_irq;
	drm_plane_helper_add(&fdev->cursor_plane, &fugu_cursor_helper_funcs);

	ret = drm_crtc_init_with_planes(drm, &fdev->crtc,
					&fdev->primary_plane,
					&fdev->cursor_plane,
					&fugu_crtc_funcs, NULL);
	if (ret)
		goto err_irq;
	drm_crtc_helper_add(&fdev->crtc, &fugu_crtc_helper_funcs);

	fdev->encoder.possible_crtcs = drm_crtc_mask(&fdev->crtc);
	ret = drm_encoder_init(drm, &fdev->encoder, &fugu_encoder_funcs,
			       DRM_MODE_ENCODER_TMDS, NULL);
	if (ret)
		goto err_irq;

	ret = drm_connector_init(drm, &fdev->connector, &fugu_connector_funcs,
				 DRM_MODE_CONNECTOR_HDMIA);
	if (ret)
		goto err_irq;
	drm_connector_helper_add(&fdev->connector, &fugu_connector_helper_funcs);
	drm_connector_attach_encoder(&fdev->connector, &fdev->encoder);

	{
		struct cec_connector_info conn_info;

		cec_fill_conn_info_from_drm(&conn_info, &fdev->connector);
		fdev->cec_notifier = cec_notifier_conn_register(&fdev->pdev->dev,
								NULL, &conn_info);
		/*
		 * Publish default HDMI physical address (1.0.0.0) when DDC EDID
		 * is not wired in KMS so /dev/cec0 is immediately configured
		 * with valid Connector Info + PA at boot (users can still
		 * override via cec-ctl --phys-addr=...).
		 */
		if (fdev->cec_notifier)
			cec_notifier_set_phys_addr(fdev->cec_notifier, 0x1000);
	}

	ret = drm_vblank_init(drm, 1);
	if (ret)
		goto err_irq;

	drm_mode_config_reset(drm);
	return 0;

err_irq:
	fugu_kms_fini(fdev);
	return ret;
}

void fugu_kms_fini(struct fugu_rgx_device *fdev)
{
	u32 pipe = (fdev->active_vdc_pipe <= 2U) ? fdev->active_vdc_pipe : 1U;

	WRITE_ONCE(fdev->vblank_enabled, false);
	hrtimer_cancel(&fdev->vblank_fallback_timer);

	if (fdev->vdc) {
		u32 base = MRFLD_PIPE_BASE(pipe);
		u32 w = fdev->scanout_width ? fdev->scanout_width : 1920U;
		u32 h = fdev->scanout_height ? fdev->scanout_height : 1080U;
		u32 stride = fdev->scanout_stride ? fdev->scanout_stride : (w * 4U);

		/*
		 * Restore the live boot stolen framebuffer at GTT offset 0 and keep
		 * MRFLD_HDMIB_ENABLE active so module unload never blanks HDMI.
		 */
		writel(MRFLD_CURSOR_MODE_DISABLE, fdev->vdc + MRFLD_CUR_CNTR(pipe));
		writel(0U, fdev->vdc + MRFLD_CUR_BASE(pipe));
		writel(0U, fdev->vdc + base + MRFLD_DSP_POS_OFF);
		writel(((h - 1U) << 16) | (w - 1U), fdev->vdc + base + MRFLD_DSP_SIZE_OFF);
		writel(stride, fdev->vdc + base + MRFLD_DSP_STRIDE_OFF);
		writel(MRFLD_DISPPLANE_ENABLE | MRFLD_DISPPLANE_BGRX888 | ((pipe & 3U) << 24),
		       fdev->vdc + base + MRFLD_DSP_CNTR_OFF);
		writel(0U, fdev->vdc + base + MRFLD_DSP_LINOFF_OFF);
		writel(0U, fdev->vdc + base + MRFLD_DSP_TILEOFF_OFF);
		writel(0U, fdev->vdc + base + MRFLD_DSP_SURF_OFF);
		if (fdev->saved_hdmib)
			writel((fdev->saved_hdmib | MRFLD_HDMIB_ENABLE) &
			       ~MRFLD_HDMIB_AUDIO_ENABLE,
			       fdev->vdc + MRFLD_HDMIB);
		writel(0xFFFFFFFFU, fdev->vdc + PSB_INT_MASK_R);
		writel(0U, fdev->vdc + PSB_INT_ENABLE_R);
		(void)readl(fdev->vdc + PSB_INT_ENABLE_R);
	}

	if (fdev->cec_notifier) {
		cec_notifier_conn_unregister(fdev->cec_notifier);
		fdev->cec_notifier = NULL;
	}

	if (fdev->irq_registered) {
		free_irq(fdev->irq, fdev);
		pci_free_irq_vectors(fdev->pdev);
		fdev->irq_registered = false;
	}
}
