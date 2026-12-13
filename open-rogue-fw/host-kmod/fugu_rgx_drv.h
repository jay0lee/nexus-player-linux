/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * fugu_rgx_drv.h - Internal shared state for the Open-Rogue PowerVR G6430
 * Atomic KMS + PSB_GTT + 2D TLA Linux 6.18+ DRM driver.
 */
#ifndef FUGU_RGX_DRV_H
#define FUGU_RGX_DRV_H

#include <linux/bitmap.h>
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/pci.h>
#include <linux/spinlock.h>
#include <linux/types.h>

#include <drm/drm_connector.h>
#include <drm/drm_crtc.h>
#include <drm/drm_device.h>
#include <drm/drm_encoder.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_plane.h>

#include "moorefield_pwr.h"
#include "../firmware/include/open_rogue_fwif.h"

#define DRIVER_NAME                 "fugu_rgx"
#define DRIVER_DESC                 "Open-Source Moorefield KMS + PowerVR G6430 2D/3D/Compute DRM Driver"
#define DRIVER_MAJOR                1
#define DRIVER_MINOR                2
#define DRIVER_PATCHLEVEL           0

/* PCI config registers for Intel Moorefield Stolen Memory & GTT */
#define MRFLD_PCI_BSM               0x5CU
#define MRFLD_PCI_BGSM              0x70U
#define PSB_PTE_VALID               0x00000001U

/* Full VDC BAR0 window (0x00000 .. 0x7FFFF) */
#define MRFLD_VDC_FULL_SIZE         0x080000U

/* VDC Pipe timing, status, primary plane, cursor & HDMI port offsets */
#define MRFLD_HTOTAL(p)             (0x060000U + (u32)(p) * 0x1000U + 0x00U)
#define MRFLD_HBLANK(p)             (0x060000U + (u32)(p) * 0x1000U + 0x04U)
#define MRFLD_HSYNC(p)              (0x060000U + (u32)(p) * 0x1000U + 0x08U)
#define MRFLD_VTOTAL(p)             (0x060000U + (u32)(p) * 0x1000U + 0x0CU)
#define MRFLD_VBLANK(p)             (0x060000U + (u32)(p) * 0x1000U + 0x10U)
#define MRFLD_VSYNC(p)              (0x060000U + (u32)(p) * 0x1000U + 0x14U)
#define MRFLD_HDMIB                 0x061140U
#define MRFLD_HDMIB_AUDIO_ENABLE    BIT(6)
#define MRFLD_HDMIB_ENABLE          BIT(31)

#define MRFLD_PIPE_BASE(p)          (0x070000U + (u32)(p) * 0x1000U)
#define MRFLD_PIPE_DSL_OFF          0x0000U
#define MRFLD_PIPE_CONF_OFF         0x0008U
#define MRFLD_PIPE_STAT_OFF         0x0024U
#define MRFLD_DSP_CNTR_OFF          0x0180U
#define MRFLD_DSP_LINOFF_OFF        0x0184U
#define MRFLD_DSP_STRIDE_OFF        0x0188U
#define MRFLD_DSP_POS_OFF           0x018CU
#define MRFLD_DSP_SIZE_OFF          0x0190U
#define MRFLD_DSP_SURF_OFF          0x019CU
#define MRFLD_DSP_TILEOFF_OFF       0x01A4U

#define MRFLD_PIPECONF_ENABLE            BIT(31)
#define MRFLD_PIPE_VBLANK_STATUS         BIT(1)
#define MRFLD_PIPE_AUDIO_UNDERRUN_STATUS BIT(10)
#define MRFLD_PIPE_AUDIO_BUFDONE_STATUS  BIT(11)
#define MRFLD_PIPE_VBLANK_ENABLE         BIT(17)
#define MRFLD_PIPE_AUDIO_UNDERRUN_ENABLE BIT(26)
#define MRFLD_PIPE_AUDIO_BUFDONE_ENABLE  BIT(27)
#define MRFLD_VDC_PIPEA_IRQ              BIT(5)
#define MRFLD_VDC_PIPEB_IRQ              BIT(4)
#define MRFLD_VDC_PIPEC_IRQ              BIT(3)

#define MRFLD_DISPPLANE_ENABLE      BIT(31)
#define MRFLD_DISPPLANE_RGB565      (0x5U << 26)
#define MRFLD_DISPPLANE_BGRX888     (0x6U << 26)
#define MRFLD_DISPPLANE_BGRA888     (0x7U << 26)
#define MRFLD_DISPPLANE_PREMULT_DIS BIT(23)

/* Hardware Cursor registers (Pipe A @ +0x00, Pipe B @ +0x40, Pipe C @ +0x60) */
#define MRFLD_CUR_CNTR(p)           (0x070080U + ((p) == 0U ? 0U : ((p) == 1U ? 0x40U : 0x60U)))
#define MRFLD_CUR_BASE(p)           (MRFLD_CUR_CNTR(p) + 0x04U)
#define MRFLD_CUR_POS(p)            (MRFLD_CUR_CNTR(p) + 0x08U)
#define MRFLD_CURSOR_MODE_DISABLE   0x00000000U
#define MRFLD_CURSOR_MODE_64_ARGB   0x00000027U
#define MRFLD_CURSOR_POS_MASK       0x000007FFU
#define MRFLD_CURSOR_POS_SIGN       0x00008000U

/* Firmware & unified 128 MiB GPU/GTT page heap */
#define FW_CODE_PAGES               16U
#define FW_DATA_PAGES               16U
#define FUGU_HEAP_PT_COUNT          64U
#define FUGU_HEAP_PAGES             (FUGU_HEAP_PT_COUNT * 512U) /* 32,768 pages = 128 MiB */
#define FUGU_CSB_ORDER              2U
#define FUGU_CSB_PAGES              (1U << FUGU_CSB_ORDER)
#define FUGU_CSB_FENCE_OFF          0x3000U
#define FUGU_SCANOUT_HEAP_PAGE      256U
#define FUGU_DYN_HEAP_START_PAGE    2560U /* 10 MiB offset (> 8.5 MiB stolen RAM) */

struct fugu_gem_object {
	struct drm_gem_shmem_object base; /* Must be first member */
	u64 gpu_vaddr;
	u64 pvr_flags;
	u32 gtt_offset;
	u32 va_start_page;
	u32 npages;
	bool gpu_pinned;
	bool gpu_mapped;
	bool cpu_mapped;
	bool wc_pat;
};

#define to_fugu_gem_obj(obj) \
	container_of(to_drm_gem_shmem_obj(obj), struct fugu_gem_object, base)

struct fugu_rgx_device {
	struct drm_device drm;
	struct pci_dev *pdev;

	void __iomem *vdc;
	void __iomem *rgx;
	void __iomem *wrapper;

	/* Intel Moorefield PSB_GTT & Stolen RAM */
	resource_size_t stolen_base;
	resource_size_t stolen_size;
	resource_size_t gtt_phys_base;
	u32 __iomem *gtt_map;
	struct page *gtt_scratch_page;

	struct mutex hw_lock;
	struct mutex mmu_lock;
	spinlock_t irq_lock;

	/* 3-level 40-bit Rogue BIF MMU tables */
	struct page *pc_page;
	struct page *pd_fw_page;
	struct page *pd_work_page;
	struct page *pd_zero_page;
	struct page *pt_fw_page;
	struct page *pt_zero_page;
	struct page *pt_work_pages[FUGU_HEAP_PT_COUNT];

	DECLARE_BITMAP(va_bitmap, FUGU_HEAP_PAGES);

	/* Firmware private code & data pages */
	struct page *code_pages[FW_CODE_PAGES];
	struct page *data_pages[FW_DATA_PAGES];

	/* Uncached Host<->FW shared ABI page & 3D job descriptor page */
	struct page *sh_page;
	bool sh_uc;
	struct open_rogue_fw_shared *sh;
	u64 sh_dma;

	struct page *job_page;
	bool job_uc;
	struct open_rogue_job_page *job;
	u64 job_dma;

	/* Kernel TLA Control Stream Buffer + 0x0 BIF Fence scratch page */
	struct page *csb_pages;
	u64 *csb_cpu;
	u64 csb_dma;

	/* Boot stolen scanout & dynamically flipped KMS scanout tracking */
	u64 scanout_gpu_va;
	u32 scanout_size;
	u32 scanout_npages;
	u64 active_scanout_gpu_va;
	u64 active_scanout_size;
	u32 active_vdc_pipe;
	u32 scanout_width;
	u32 scanout_height;
	u32 scanout_stride;

	/* Atomic KMS objects & VBlank IRQ / fallback timer */
	struct drm_plane primary_plane;
	struct drm_plane cursor_plane;
	struct drm_crtc crtc;
	struct drm_encoder encoder;
	struct drm_connector connector;
	struct drm_display_mode boot_mode;
	u32 saved_hdmib;

	int irq;
	bool irq_registered;
	u32 vdc_irq_mask;
	atomic_t vblank_irqs;
	bool vblank_enabled;
	bool audio_irq_enabled;
	struct fugu_hdmi_audio *hdmi_audio;
	struct cec_notifier *cec_notifier;
	struct drm_pending_vblank_event *pending_vblank_event;
	struct hrtimer vblank_fallback_timer;

	/* Runtime state & telemetry */
	bool fw_running;
	bool in_reset;
	u32 next_seq;
	u64 gpu_resets;
	u64 total_ops_submitted;
};

#define to_fugu_dev(d) container_of(d, struct fugu_rgx_device, drm)

int fugu_send_cmd_locked(struct fugu_rgx_device *fdev, u32 opcode,
			 u64 dev_vaddr, u32 arg0, u32 arg1);
int fugu_gem_ensure_gtt_mapped(struct fugu_rgx_device *fdev,
			       struct fugu_gem_object *fbo);

int fugu_gtt_init(struct fugu_rgx_device *fdev);
void fugu_gtt_fini(struct fugu_rgx_device *fdev);
void fugu_gtt_map_pages_locked(struct fugu_rgx_device *fdev, u32 start_page,
			       struct page **pages, u32 npages);
void fugu_gtt_unmap_pages_locked(struct fugu_rgx_device *fdev, u32 start_page,
				 u32 npages);

int fugu_kms_init(struct fugu_rgx_device *fdev);
void fugu_kms_fini(struct fugu_rgx_device *fdev);
void fugu_kms_set_audio_irq(struct fugu_rgx_device *fdev, bool enable);

int fugu_hdmi_audio_init(struct fugu_rgx_device *fdev);
void fugu_hdmi_audio_fini(struct fugu_rgx_device *fdev);
void fugu_hdmi_audio_irq(struct fugu_rgx_device *fdev, u32 pipe_stat);

#endif /* FUGU_RGX_DRV_H */
