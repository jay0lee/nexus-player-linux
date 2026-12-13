/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * fugu_rgx_pvr.h - Standard Linux DRM_IOCTL_PVR_* 3D/Compute UAPI support
 * for the PowerVR G6430 (BVNC 1.72.4.12) open-rogue-fw driver.
 */
#ifndef FUGU_RGX_PVR_H
#define FUGU_RGX_PVR_H

#include <drm/drm_device.h>
#include <drm/drm_file.h>
#include <uapi/drm/pvr_drm.h>

/* Forward-compatible FW_INFO query supported by Mesa main (drm version >= 1.1) */
#ifndef DRM_PVR_DEV_QUERY_FW_INFO_GET
#define DRM_PVR_DEV_QUERY_FW_INFO_GET 6U
struct fugu_drm_pvr_dev_query_fw_info {
	__u32 major_version;
	__u32 minor_version;
};
#endif

/* Standard PowerVR Rogue 40-bit heap bases (matching upstream pvr_rogue_heap_config.h) */
#define FUGU_PVR_GENERAL_HEAP_BASE        0x0000008000000000ULL
#define FUGU_PVR_GENERAL_HEAP_SIZE        (128ULL << 30)
#define FUGU_PVR_PDSCODEDATA_HEAP_BASE    0x000000DA00000000ULL
#define FUGU_PVR_PDSCODEDATA_HEAP_SIZE    (4ULL << 30)
#define FUGU_PVR_RGNHDR_HEAP_BASE         0x000000DBF0000000ULL
#define FUGU_PVR_RGNHDR_HEAP_SIZE         (256ULL << 20)
#define FUGU_PVR_USCCODE_HEAP_BASE        0x000000E000000000ULL
#define FUGU_PVR_USCCODE_HEAP_SIZE        (4ULL << 30)
#define FUGU_PVR_TRANSFER_FRAG_HEAP_BASE  0x000000E400000000ULL
#define FUGU_PVR_TRANSFER_FRAG_HEAP_SIZE  (16ULL << 30)
#define FUGU_PVR_VISTEST_HEAP_BASE        0x000000F200000000ULL
#define FUGU_PVR_VISTEST_HEAP_SIZE        (2ULL << 20)

/* PowerVR G6430 BVNC 1.72.4.12 packed GPU ID: (B<<48)|(V<<32)|(N<<16)|C */
#define FUGU_G6430_BVNC_PACKED \
	((1ULL << 48) | (72ULL << 32) | (4ULL << 16) | 12ULL)

int fugu_pvr_open(struct drm_device *dev, struct drm_file *file);
void fugu_pvr_postclose(struct drm_device *dev, struct drm_file *file);

int fugu_pvr_ioctl_dev_query(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_create_bo(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_get_bo_mmap_offset(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_create_vm_context(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_destroy_vm_context(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_vm_map(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_vm_unmap(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_create_context(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_destroy_context(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_create_free_list(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_destroy_free_list(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_create_hwrt_dataset(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_destroy_hwrt_dataset(struct drm_device *dev, void *data, struct drm_file *file);
int fugu_pvr_ioctl_submit_jobs(struct drm_device *dev, void *data, struct drm_file *file);

#endif /* FUGU_RGX_PVR_H */
