/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * fugu_rgx_drm.h - Clean-room Linux DRM UAPI for PowerVR Rogue 2D TLA
 * hardware acceleration via open-rogue-fw.
 */
#ifndef _UAPI_FUGU_RGX_DRM_H_
#define _UAPI_FUGU_RGX_DRM_H_

#include <drm/drm.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define FUGU_RGX_DRM_ABI_VERSION    2U

/*
 * Reserved GEM pseudo-handle representing the pre-mapped 1920x1080 32bpp
 * simpledrm HDMI scanout framebuffer in stolen DRAM.
 */
#define FUGU_HANDLE_SCANOUT         0xFFFFFFFFU

/* Pixel format codes (matching Rogue TLA hardware surface descriptors) */
#define FUGU_PIXFMT_U8              0x04U /* 8bpp byte/alpha mask */
#define FUGU_PIXFMT_RGB565          0x05U /* 16bpp RGB565 */
#define FUGU_PIXFMT_ARGB8888        0x0DU /* 32bpp XRGB8888 / ARGB8888 */

/* Flags for DRM_IOCTL_FUGU_GEM_CREATE */
#define FUGU_GEM_FLAG_WC            (1U << 0) /* Write-combined CPU mapping */

/* 2D operation codes for struct drm_fugu_2d_op */
#define FUGU_2D_OP_FILL             1U
#define FUGU_2D_OP_BLIT             2U

/* Flags for DRM_IOCTL_FUGU_TLA_SUBMIT */
#define FUGU_SUBMIT_WAIT_VBLANK     (1U << 0) /* Sync kick to VDC VBlank */

struct drm_fugu_get_info {
	__u32 abi_version;
	__u32 fw_state;
	__u32 hw_core_id_lo;
	__u32 hw_core_id_hi;
	__u32 hw_core_rev;
	__u32 hw_meta_id;
	__u32 scanout_width;
	__u32 scanout_height;
	__u32 scanout_stride;
	__u32 scanout_size;
	__u32 active_vdc_pipe;
	__u32 vblank_irqs;
	__u64 tla_kicks_done;
	__u64 ops_submitted;
};

struct drm_fugu_gem_create {
	__u64 size;        /* in/out: requested bytes -> page-aligned bytes */
	__u32 flags;       /* in: FUGU_GEM_FLAG_* */
	__u32 handle;      /* out: GEM buffer handle */
	__u64 mmap_offset; /* out: offset for mmap() on DRM fd */
	__u64 gpu_vaddr;   /* out: 40-bit RGX virtual address */
};

struct drm_fugu_gem_mmap {
	__u32 handle;      /* in: GEM buffer handle */
	__u32 pad;
	__u64 mmap_offset; /* out: offset for mmap() on DRM fd */
};

struct drm_fugu_gem_cpu_sync {
	__u32 handle;      /* in: GEM buffer handle */
	__u32 flags;       /* in: reserved (0) */
	__u64 offset;      /* in: byte offset within BO */
	__u64 length;      /* in: byte length (0 = entire BO) */
};

struct drm_fugu_wait_vblank {
	__u32 timeout_us;  /* in: max wait in microseconds (0 -> 20000) */
	__u32 scanline;    /* out: VDC pipe scanline at wakeup */
};

struct drm_fugu_2d_op {
	__u32 op;          /* FUGU_2D_OP_FILL or FUGU_2D_OP_BLIT */
	__u32 fmt;         /* FUGU_PIXFMT_* */
	__u32 dst_handle;  /* GEM handle or FUGU_HANDLE_SCANOUT */
	__u32 src_handle;  /* GEM handle or FUGU_HANDLE_SCANOUT (BLIT only) */
	__u32 dst_offset;  /* Byte offset inside dst BO (64B aligned) */
	__u32 src_offset;  /* Byte offset inside src BO (64B aligned) */
	__u32 dst_stride;  /* Destination stride in bytes */
	__u32 src_stride;  /* Source stride in bytes (BLIT only) */
	__u32 src_x;
	__u32 src_y;
	__u32 dst_x;
	__u32 dst_y;
	__u32 w;
	__u32 h;
	__u32 color;       /* Solid fill colour (0xAARRGGBB for 32bpp) */
	__u32 rop4;        /* Optional custom 16-bit ROP4 (0 = standard copy) */
};

struct drm_fugu_tla_submit {
	__u64 ops_ptr;     /* Pointer to array of struct drm_fugu_2d_op */
	__u32 num_ops;     /* Number of operations in array (1..4096) */
	__u32 flags;       /* FUGU_SUBMIT_* */
	__u32 kicks_sent;  /* out: number of hardware TLA streams dispatched */
	__u32 pad;
};

/* Placed at 0x30+ so 0x00..0x0D remain 100% compliant with upstream DRM_IOCTL_PVR_* */
#define DRM_FUGU_GET_INFO       0x30
#define DRM_FUGU_GEM_CREATE     0x31
#define DRM_FUGU_GEM_MMAP       0x32
#define DRM_FUGU_GEM_CPU_SYNC   0x33
#define DRM_FUGU_WAIT_VBLANK    0x34
#define DRM_FUGU_TLA_SUBMIT     0x35

#define DRM_IOCTL_FUGU_GET_INFO \
	DRM_IOR(DRM_COMMAND_BASE + DRM_FUGU_GET_INFO, struct drm_fugu_get_info)
#define DRM_IOCTL_FUGU_GEM_CREATE \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_FUGU_GEM_CREATE, struct drm_fugu_gem_create)
#define DRM_IOCTL_FUGU_GEM_MMAP \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_FUGU_GEM_MMAP, struct drm_fugu_gem_mmap)
#define DRM_IOCTL_FUGU_GEM_CPU_SYNC \
	DRM_IOW(DRM_COMMAND_BASE + DRM_FUGU_GEM_CPU_SYNC, struct drm_fugu_gem_cpu_sync)
#define DRM_IOCTL_FUGU_WAIT_VBLANK \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_FUGU_WAIT_VBLANK, struct drm_fugu_wait_vblank)
#define DRM_IOCTL_FUGU_TLA_SUBMIT \
	DRM_IOWR(DRM_COMMAND_BASE + DRM_FUGU_TLA_SUBMIT, struct drm_fugu_tla_submit)

#if defined(__cplusplus)
}
#endif

#endif /* _UAPI_FUGU_RGX_DRM_H_ */
