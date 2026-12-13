// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fugu_rgx_pvr.c - Clean-room Linux DRM_IOCTL_PVR_* implementation for the
 * PowerVR G6430 (BVNC 1.72.4.12) on Intel Moorefield / Nexus Player.
 *
 * Implements:
 *   - All 14 upstream DRM_IOCTL_PVR_* ioctls (Mesa pvr + pco + zink compatible)
 *   - Per-process 40-bit 3-level Rogue BIF MMU VM contexts
 *   - Parameter Manager (PM) freelists with dynamic grow & SPM partial render
 *   - HWRT dataset macrotile/multisample state computation
 *   - Binary and timeline drm_syncobj wait/signal handling
 *   - KMD command stream decoding for Compute, Transfer (TQ_3D), Geometry (TA),
 *     and Fragment (3D/PR) jobs dispatched to open-rogue-fw on META2.
 */

#include <linux/bitops.h>
#include <linux/cacheflush.h>
#include <linux/dma-fence.h>
#include <linux/dma-fence-chain.h>
#include <linux/io.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/math.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/scatterlist.h>
#include <linux/set_memory.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/xarray.h>

#include <drm/drm_gem.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_syncobj.h>
#include <uapi/drm/pvr_drm.h>

#include "fugu_rgx_drv.h"
#include "fugu_rgx_pvr.h"
#include "../firmware/include/rogue_cr.h"
#include "../firmware/include/open_rogue_fwif.h"

/* Series 6 G6430 (1.72.4.12) architectural parameters */
#define G6430_TILE_SIZE_X                  32U
#define G6430_TILE_SIZE_Y                  32U
#define G6430_ISP_SAMPLES_PER_PIXEL        1U
#define G6430_NUM_CLUSTERS                 4U
#define G6430_NUM_PHANTOMS                 1U
#define G6430_COMMON_STORE_DWORDS          (1280U * 4U * 4U)
#define G6430_MAX_PARTITIONS               8U
#define G6430_PARTITION_SPACE_SIZE         (G6430_MAX_PARTITIONS * 1024U)
#define G6430_COMMON_STORE_ALLOC_SIZE      (G6430_COMMON_STORE_DWORDS - 1024U - G6430_PARTITION_SPACE_SIZE)
#define G6430_MAX_COEFFS                   (G6430_COMMON_STORE_ALLOC_SIZE - (4U * 1024U + 1024U + 2048U))
#define G6430_CDM_MAX_LOCAL_MEM_REGS       4096U
#define G6430_FL_MIN_PAGES                 50U
#define G6430_FL_MAX_PAGES                 65536U /* 256 MiB virtual ceiling (allocates only initial_num_pages) */

struct fugu_pvr_vma {
	struct list_head node;
	struct drm_gem_object *obj;
	u64 device_addr;
	u64 bo_offset;
	u64 size;
	u32 flags;
};

struct fugu_pvr_vm_ctx {
	struct kref ref;
	struct fugu_rgx_device *fdev;
	struct mutex lock;
	struct page *pc_page;
	struct page *pd_pages[1024];
	struct page ***pt_pages; /* [1024] -> array of 512 PT pages */
	struct page *zero_pt_page;
	struct page *zero_pd_page;
	struct list_head vmas;
};

struct fugu_pvr_fl_block {
	struct list_head node;
	struct page **pages;
	u32 num_pages;
};

struct fugu_pvr_free_list {
	struct kref ref;
	struct fugu_rgx_device *fdev;
	struct fugu_pvr_vm_ctx *vm_ctx;
	struct mutex lock;
	struct drm_gem_object *fl_bo;
	u64 fl_bo_offset;
	u64 free_list_gpu_addr;
	u32 initial_num_pages;
	u32 max_num_pages;
	u32 grow_num_pages;
	u32 grow_threshold;
	u32 current_pages;
	u64 active_base_va;
	u32 live_sp;
	u32 pb_pages;
	u32 mmu_pages;
	struct list_head blocks;
};

struct fugu_pvr_hwrt_dataset {
	struct kref ref;
	struct fugu_rgx_device *fdev;
	struct fugu_pvr_free_list *free_lists[2]; /* 0=local, 1=global */
	u64 tpc_dev_addr;
	u32 tpc_size;
	u32 tpc_stride;
	u64 vheap_table_dev_addr;
	u64 rtc_dev_addr;
	struct drm_pvr_create_hwrt_rt_data_args rt_data[2];
	u32 width;
	u32 height;
	u32 samples;
	u32 layers;
	/* Precomputed hardware geometry/ISP register fields */
	u32 te_aa;
	u32 te_mtile1;
	u32 te_mtile2;
	u32 te_screen;
	u32 mtile_stride;
	u32 region_header_size;
	u32 ppp_screen;
	u32 isp_mtile_size;
	u64 multi_sample_ctl;
	u64 flipped_multi_sample_ctl;
	/* Per-rt_data live PM state captured between GEOM and FRAG */
	struct open_rogue_pm_state rt_pm_state[2];
	bool rt_has_geom[2];
};

struct fugu_pvr_ctx {
	struct kref ref;
	struct fugu_rgx_device *fdev;
	struct fugu_pvr_vm_ctx *vm_ctx;
	u32 type;
	u64 callstack_addr;
	/* Static Compute context state */
	u64 cdm_context_pds0;
	u64 cdm_context_pds1;
	u64 cdm_terminate_pds0;
	u64 cdm_terminate_pds1;
	u64 cdm_resume_pds0;
	/* Static Render context state */
	u64 vdm_context_state_base;
	u64 vdm_context_state_resume;
	u64 ta_context_state_base;
};

struct fugu_pvr_file {
	struct fugu_rgx_device *fdev;
	struct xarray vm_ctx_handles;
	struct xarray ctx_handles;
	struct xarray fl_handles;
	struct xarray hwrt_handles;
};

/*
 * Static Heap & Data Area Definitions (exact match with upstream Linux pvr_vm.c)
 */
static const struct drm_pvr_heap fugu_pvr_heaps[DRM_PVR_HEAP_COUNT] = {
	[DRM_PVR_HEAP_GENERAL] = {
		.base = FUGU_PVR_GENERAL_HEAP_BASE,
		.size = FUGU_PVR_GENERAL_HEAP_SIZE,
		.flags = 0,
		.page_size_log2 = PAGE_SHIFT,
	},
	[DRM_PVR_HEAP_PDS_CODE_DATA] = {
		.base = FUGU_PVR_PDSCODEDATA_HEAP_BASE,
		.size = FUGU_PVR_PDSCODEDATA_HEAP_SIZE,
		.flags = 0,
		.page_size_log2 = PAGE_SHIFT,
	},
	[DRM_PVR_HEAP_USC_CODE] = {
		.base = FUGU_PVR_USCCODE_HEAP_BASE,
		.size = FUGU_PVR_USCCODE_HEAP_SIZE,
		.flags = 0,
		.page_size_log2 = PAGE_SHIFT,
	},
	[DRM_PVR_HEAP_RGNHDR] = {
		.base = FUGU_PVR_RGNHDR_HEAP_BASE,
		.size = 0, /* Only exposed on BRN63142 cores (matches upstream pvr_vm.c) */
		.flags = 0,
		.page_size_log2 = PAGE_SHIFT,
	},
	[DRM_PVR_HEAP_VIS_TEST] = {
		.base = FUGU_PVR_VISTEST_HEAP_BASE,
		.size = FUGU_PVR_VISTEST_HEAP_SIZE,
		.flags = 0,
		.page_size_log2 = PAGE_SHIFT,
	},
	[DRM_PVR_HEAP_TRANSFER_FRAG] = {
		.base = FUGU_PVR_TRANSFER_FRAG_HEAP_BASE,
		.size = FUGU_PVR_TRANSFER_FRAG_HEAP_SIZE,
		.flags = 0,
		.page_size_log2 = PAGE_SHIFT,
	},
};

static const struct drm_pvr_static_data_area fugu_pvr_static_areas[] = {
	{
		.area_usage = DRM_PVR_STATIC_DATA_AREA_FENCE,
		.location_heap_id = DRM_PVR_HEAP_GENERAL,
		.offset = 0,
		.size = 128,
	},
	{
		.area_usage = DRM_PVR_STATIC_DATA_AREA_YUV_CSC,
		.location_heap_id = DRM_PVR_HEAP_GENERAL,
		.offset = 128,
		.size = 1024,
	},
	{
		.area_usage = DRM_PVR_STATIC_DATA_AREA_VDM_SYNC,
		.location_heap_id = DRM_PVR_HEAP_PDS_CODE_DATA,
		.offset = 0,
		.size = 128,
	},
	{
		.area_usage = DRM_PVR_STATIC_DATA_AREA_EOT,
		.location_heap_id = DRM_PVR_HEAP_PDS_CODE_DATA,
		.offset = 128,
		.size = 128,
	},
	{
		.area_usage = DRM_PVR_STATIC_DATA_AREA_VDM_SYNC,
		.location_heap_id = DRM_PVR_HEAP_USC_CODE,
		.offset = 0,
		.size = 128,
	},
};

/*
 * Per-Process 40-Bit 3-Level Rogue BIF MMU Helpers
 */
static void fugu_pvr_vm_ctx_release(struct kref *kref)
{
	struct fugu_pvr_vm_ctx *vm = container_of(kref, struct fugu_pvr_vm_ctx, ref);
	struct fugu_pvr_vma *vma, *tmp;
	unsigned int i, j;

	list_for_each_entry_safe(vma, tmp, &vm->vmas, node) {
		list_del(&vma->node);
		drm_gem_object_put(vma->obj);
		kfree(vma);
	}

	if (vm->pt_pages) {
		for (i = 0; i < 1024U; i++) {
			if (!vm->pt_pages[i])
				continue;
			for (j = 0; j < 512U; j++) {
				if (vm->pt_pages[i][j] &&
				    vm->pt_pages[i][j] != vm->zero_pt_page)
					__free_page(vm->pt_pages[i][j]);
			}
			kfree(vm->pt_pages[i]);
		}
		kfree(vm->pt_pages);
	}

	for (i = 0; i < 1024U; i++) {
		if (vm->pd_pages[i] && vm->pd_pages[i] != vm->zero_pd_page)
			__free_page(vm->pd_pages[i]);
	}
	if (vm->zero_pt_page)
		__free_page(vm->zero_pt_page);
	if (vm->zero_pd_page)
		__free_page(vm->zero_pd_page);
	if (vm->pc_page)
		__free_page(vm->pc_page);

	kfree(vm);
}

static void fugu_pvr_vm_ctx_put(struct fugu_pvr_vm_ctx *vm)
{
	if (vm)
		kref_put(&vm->ref, fugu_pvr_vm_ctx_release);
}

static struct fugu_pvr_vm_ctx *fugu_pvr_vm_ctx_lookup(struct fugu_pvr_file *pf, u32 handle)
{
	struct fugu_pvr_vm_ctx *vm;

	xa_lock(&pf->vm_ctx_handles);
	vm = xa_load(&pf->vm_ctx_handles, handle);
	if (vm && !kref_get_unless_zero(&vm->ref))
		vm = NULL;
	xa_unlock(&pf->vm_ctx_handles);
	return vm;
}

static int fugu_pvr_vm_set_pte_locked(struct fugu_pvr_vm_ctx *vm, u64 vaddr,
				      u64 phys_addr, u64 pte_flags)
{
	u32 pc_idx = (u32)((vaddr >> 30) & 0x3FFULL);
	u32 pd_idx = (u32)((vaddr >> 21) & 0x1FFULL);
	u32 pt_idx = (u32)((vaddr >> 12) & 0x1FFULL);
	u32 *pc;
	u64 *pd, *pt;

	if (!vm->pd_pages[pc_idx]) {
		struct page *pd_pg = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);

		if (!pd_pg)
			return -ENOMEM;
		clflush_cache_range(page_address(pd_pg), PAGE_SIZE);
		vm->pd_pages[pc_idx] = pd_pg;
		pc = page_address(vm->pc_page);
		pc[pc_idx] = ((u32)(page_to_phys(pd_pg) >> 12) << 4) | RGX_MMU_PCE_VALID;
		clflush_cache_range(&pc[pc_idx], sizeof(u32));
	}

	if (!vm->pt_pages[pc_idx]) {
		vm->pt_pages[pc_idx] = kcalloc(512U, sizeof(struct page *), GFP_KERNEL);
		if (!vm->pt_pages[pc_idx])
			return -ENOMEM;
	}

	if (!vm->pt_pages[pc_idx][pd_idx]) {
		struct page *pt_pg = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);

		if (!pt_pg)
			return -ENOMEM;
		clflush_cache_range(page_address(pt_pg), PAGE_SIZE);
		vm->pt_pages[pc_idx][pd_idx] = pt_pg;
		pd = page_address(vm->pd_pages[pc_idx]);
		pd[pd_idx] = (page_to_phys(pt_pg) & 0x000000FFFFFFF000ULL) | RGX_MMU_PDE_VALID;
		clflush_cache_range(&pd[pd_idx], sizeof(u64));
	}

	pt = page_address(vm->pt_pages[pc_idx][pd_idx]);
	if (pte_flags)
		pt[pt_idx] = (phys_addr & 0x000000FFFFFFF000ULL) | pte_flags;
	else
		pt[pt_idx] = 0ULL;
	clflush_cache_range(&pt[pt_idx], sizeof(u64));
	return 0;
}

static int fugu_pvr_vm_map_pages_locked(struct fugu_pvr_vm_ctx *vm,
					struct drm_gem_object *obj,
					u64 device_addr, u64 bo_offset,
					u64 size, u64 pte_flags)
{
	struct drm_gem_shmem_object *shmem = to_drm_gem_shmem_obj(obj);
	struct sg_table *sgt;
	struct sg_page_iter piter;
	u64 cur_bo_off = 0, mapped = 0;
	int ret;

	sgt = drm_gem_shmem_get_pages_sgt(shmem);
	if (IS_ERR(sgt))
		return PTR_ERR(sgt);

	for_each_sgtable_page(sgt, &piter, 0) {
		if (cur_bo_off >= bo_offset && mapped < size) {
			struct page *pg = sg_page_iter_page(&piter);
			u64 pa = page_to_phys(pg);

			ret = fugu_pvr_vm_set_pte_locked(vm, device_addr + mapped,
							 pa, pte_flags);
			if (ret)
				return ret;
			mapped += PAGE_SIZE;
			if (mapped >= size)
				break;
		}
		cur_bo_off += PAGE_SIZE;
	}
	wmb();
	return (mapped == size) ? 0 : -EINVAL;
}

static void fugu_pvr_vm_unmap_range_locked(struct fugu_pvr_vm_ctx *vm,
					   u64 device_addr, u64 size)
{
	u64 off;

	for (off = 0; off < size; off += PAGE_SIZE) {
		u64 vaddr = device_addr + off;
		u32 pc_idx = (u32)((vaddr >> 30) & 0x3FFULL);
		u32 pd_idx = (u32)((vaddr >> 21) & 0x1FFULL);
		u32 pt_idx = (u32)((vaddr >> 12) & 0x1FFULL);

		if (vm->pt_pages[pc_idx] && vm->pt_pages[pc_idx][pd_idx]) {
			u64 *pt = page_address(vm->pt_pages[pc_idx][pd_idx]);

			pt[pt_idx] = 0ULL;
			clflush_cache_range(&pt[pt_idx], sizeof(u64));
		}
	}
	wmb();
}

static int fugu_pvr_vm_find_bo(struct fugu_pvr_vm_ctx *vm, u64 device_addr,
			       struct drm_gem_object **obj_out, u64 *off_out)
{
	struct fugu_pvr_vma *vma;
	int ret = -ENOENT;

	mutex_lock(&vm->lock);
	list_for_each_entry(vma, &vm->vmas, node) {
		if (device_addr >= vma->device_addr &&
		    device_addr < vma->device_addr + vma->size) {
			drm_gem_object_get(vma->obj);
			*obj_out = vma->obj;
			*off_out = vma->bo_offset + (device_addr - vma->device_addr);
			ret = 0;
			break;
		}
	}
	mutex_unlock(&vm->lock);
	return ret;
}

/*
 * Freelist Lifecycle & Dynamic Grow Helpers
 */
static void fugu_pvr_fl_release(struct kref *kref)
{
	struct fugu_pvr_free_list *fl = container_of(kref, struct fugu_pvr_free_list, ref);
	struct fugu_pvr_fl_block *blk, *tmp;
	u32 i;

	list_for_each_entry_safe(blk, tmp, &fl->blocks, node) {
		list_del(&blk->node);
		for (i = 0; i < blk->num_pages; i++)
			if (blk->pages[i])
				__free_page(blk->pages[i]);
		kvfree(blk->pages);
		kfree(blk);
	}
	if (fl->fl_bo)
		drm_gem_object_put(fl->fl_bo);
	fugu_pvr_vm_ctx_put(fl->vm_ctx);
	kfree(fl);
}

static void fugu_pvr_fl_put(struct fugu_pvr_free_list *fl)
{
	if (fl)
		kref_put(&fl->ref, fugu_pvr_fl_release);
}

static struct fugu_pvr_free_list *fugu_pvr_fl_lookup(struct fugu_pvr_file *pf, u32 handle)
{
	struct fugu_pvr_free_list *fl;

	xa_lock(&pf->fl_handles);
	fl = xa_load(&pf->fl_handles, handle);
	if (fl && !kref_get_unless_zero(&fl->ref))
		fl = NULL;
	xa_unlock(&pf->fl_handles);
	return fl;
}

static int fugu_pvr_fl_append_pages_locked(struct fugu_pvr_free_list *fl, u32 num_pages)
{
	struct drm_gem_shmem_object *shmem = to_drm_gem_shmem_obj(fl->fl_bo);
	struct fugu_pvr_fl_block *blk;
	u32 start_idx, byte_off, i;
	u64 total_bo_pages;

	if (!num_pages || fl->current_pages + num_pages > fl->max_num_pages)
		return -ENOSPC;
	if (!shmem->pages)
		return -EINVAL;

	total_bo_pages = fl->fl_bo->size >> PAGE_SHIFT;
	start_idx = fl->max_num_pages - fl->current_pages - num_pages;
	byte_off = (start_idx * sizeof(u32)) & ~15U;
	if (fl->fl_bo_offset + byte_off + (u64)num_pages * sizeof(u32) > fl->fl_bo->size)
		return -ENOSPC;

	blk = kzalloc(sizeof(*blk), GFP_KERNEL);
	if (!blk)
		return -ENOMEM;

	blk->pages = kvcalloc(num_pages, sizeof(struct page *), GFP_KERNEL);
	if (!blk->pages) {
		kfree(blk);
		return -ENOMEM;
	}
	blk->num_pages = num_pages;

	for (i = 0; i < num_pages; i++) {
		blk->pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
		if (!blk->pages[i]) {
			while (i--)
				__free_page(blk->pages[i]);
			kvfree(blk->pages);
			kfree(blk);
			return -ENOMEM;
		}
		clflush_cache_range(page_address(blk->pages[i]), PAGE_SIZE);
	}

	/* Write PFNs directly via pinned shmem pages (avoids vmap on WC pages) */
	for (i = 0; i < num_pages; i++) {
		u64 pos = fl->fl_bo_offset + byte_off + (u64)i * sizeof(u32);
		u64 pg_idx = pos >> PAGE_SHIFT;
		u32 pg_off = (u32)(pos & ~PAGE_MASK);
		u32 *slot;

		if (pg_idx >= total_bo_pages)
			break;
		slot = (u32 *)((u8 *)page_address(shmem->pages[pg_idx]) + pg_off);
		*slot = (u32)(page_to_phys(blk->pages[i]) >> PAGE_SHIFT);
		clflush_cache_range(slot, sizeof(u32));
	}
	wmb();

	list_add_tail(&blk->node, &fl->blocks);
	fl->current_pages += num_pages;
	fl->active_base_va = fl->free_list_gpu_addr + byte_off;
	fl->live_sp = fl->current_pages - 1U;
	return 0;
}

/*
 * HWRT Dataset Helpers (matching upstream pvr_hwrt.c)
 */
static void fugu_pvr_hwrt_release(struct kref *kref)
{
	struct fugu_pvr_hwrt_dataset *hwrt =
		container_of(kref, struct fugu_pvr_hwrt_dataset, ref);

	fugu_pvr_fl_put(hwrt->free_lists[0]);
	fugu_pvr_fl_put(hwrt->free_lists[1]);
	kfree(hwrt);
}

static void fugu_pvr_hwrt_put(struct fugu_pvr_hwrt_dataset *hwrt)
{
	if (hwrt)
		kref_put(&hwrt->ref, fugu_pvr_hwrt_release);
}

static struct fugu_pvr_hwrt_dataset *fugu_pvr_hwrt_lookup(struct fugu_pvr_file *pf, u32 handle)
{
	struct fugu_pvr_hwrt_dataset *hwrt;

	xa_lock(&pf->hwrt_handles);
	hwrt = xa_load(&pf->hwrt_handles, handle);
	if (hwrt && !kref_get_unless_zero(&hwrt->ref))
		hwrt = NULL;
	xa_unlock(&pf->hwrt_handles);
	return hwrt;
}

static u64 fugu_compute_multisamplectl(u32 samples, bool y_flip)
{
	static const struct {
		u8 x[8];
		u8 y[8];
	} pos[4] = {
		{ { 8 }, { 8 } },
		{ { 12, 4 }, { 12, 4 } },
		{ { 6, 14, 2, 10 }, { 2, 6, 10, 14 } },
		{ { 9, 7, 13, 5, 3, 1, 11, 15 }, { 5, 11, 9, 3, 13, 7, 15, 1 } },
	};
	int idx = clamp_t(int, fls(samples) - 1, 0, 3);
	u64 val = 0;
	u32 i;

	for (i = 0; i < 8U; i++) {
		u8 yv = y_flip ? ((16U - pos[idx].y[i]) & 0xFU) : pos[idx].y[i];

		val |= ((u64)pos[idx].x[i]) << (i * 8U);
		val |= ((u64)yv) << (i * 8U + 4U);
	}
	return val;
}

/*
 * Context Helpers
 */
static void fugu_pvr_ctx_release(struct kref *kref)
{
	struct fugu_pvr_ctx *ctx = container_of(kref, struct fugu_pvr_ctx, ref);

	fugu_pvr_vm_ctx_put(ctx->vm_ctx);
	kfree(ctx);
}

static void fugu_pvr_ctx_put(struct fugu_pvr_ctx *ctx)
{
	if (ctx)
		kref_put(&ctx->ref, fugu_pvr_ctx_release);
}

static struct fugu_pvr_ctx *fugu_pvr_ctx_lookup(struct fugu_pvr_file *pf, u32 handle)
{
	struct fugu_pvr_ctx *ctx;

	xa_lock(&pf->ctx_handles);
	ctx = xa_load(&pf->ctx_handles, handle);
	if (ctx && !kref_get_unless_zero(&ctx->ref))
		ctx = NULL;
	xa_unlock(&pf->ctx_handles);
	return ctx;
}

/*
 * KMD Binary Command Stream Reader (exact match with pvr_stream.c & kmd_stream.xml)
 */
struct fugu_stream_reader {
	const u8 *buf;
	u32 off;
	u32 len;
};

static int sr_init(struct fugu_stream_reader *sr, const u8 *buf, u32 total_len,
		   u32 *main_len_out)
{
	u32 main_len, pad;

	if (!buf || total_len < 8U)
		return -EINVAL;
	memcpy(&main_len, buf, 4U);
	memcpy(&pad, buf + 4U, 4U);
	if (pad != 0U || main_len < 8U || main_len > total_len)
		return -EINVAL;
	sr->buf = buf;
	sr->off = 8U;
	sr->len = main_len;
	if (main_len_out)
		*main_len_out = main_len;
	return 0;
}

static int sr_get(struct fugu_stream_reader *sr, void *dst, u32 sz, u32 align)
{
	sr->off = ALIGN(sr->off, align);
	if (sr->off + sz > sr->len)
		return -EINVAL;
	memcpy(dst, sr->buf + sr->off, sz);
	sr->off += sz;
	return 0;
}

static int sr_u32(struct fugu_stream_reader *sr, u32 *out)
{
	return sr_get(sr, out, sizeof(u32), sizeof(u32));
}

static int sr_u64(struct fugu_stream_reader *sr, u64 *out)
{
	return sr_get(sr, out, sizeof(u64), sizeof(u64));
}

/*
 * DRM File Open / Close
 */
int fugu_pvr_open(struct drm_device *dev, struct drm_file *file)
{
	struct fugu_pvr_file *pf;

	pf = kzalloc(sizeof(*pf), GFP_KERNEL);
	if (!pf)
		return -ENOMEM;

	pf->fdev = to_fugu_dev(dev);
	xa_init_flags(&pf->vm_ctx_handles, XA_FLAGS_ALLOC1);
	xa_init_flags(&pf->ctx_handles, XA_FLAGS_ALLOC1);
	xa_init_flags(&pf->fl_handles, XA_FLAGS_ALLOC1);
	xa_init_flags(&pf->hwrt_handles, XA_FLAGS_ALLOC1);
	file->driver_priv = pf;
	return 0;
}

void fugu_pvr_postclose(struct drm_device *dev, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	unsigned long idx;
	void *entry;

	(void)dev;
	if (!pf)
		return;

	xa_for_each(&pf->ctx_handles, idx, entry) {
		xa_erase(&pf->ctx_handles, idx);
		fugu_pvr_ctx_put(entry);
	}
	xa_for_each(&pf->hwrt_handles, idx, entry) {
		xa_erase(&pf->hwrt_handles, idx);
		fugu_pvr_hwrt_put(entry);
	}
	xa_for_each(&pf->fl_handles, idx, entry) {
		xa_erase(&pf->fl_handles, idx);
		fugu_pvr_fl_put(entry);
	}
	xa_for_each(&pf->vm_ctx_handles, idx, entry) {
		xa_erase(&pf->vm_ctx_handles, idx);
		fugu_pvr_vm_ctx_put(entry);
	}

	xa_destroy(&pf->ctx_handles);
	xa_destroy(&pf->hwrt_handles);
	xa_destroy(&pf->fl_handles);
	xa_destroy(&pf->vm_ctx_handles);
	kfree(pf);
	file->driver_priv = NULL;
}

/*
 * IOCTL 0x00: DRM_IOCTL_PVR_DEV_QUERY
 */
int fugu_pvr_ioctl_dev_query(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct drm_pvr_ioctl_dev_query_args *args = data;
	void __user *uptr = u64_to_user_ptr(args->pointer);

	(void)dev;
	(void)file;

	switch (args->type) {
	case DRM_PVR_DEV_QUERY_GPU_INFO_GET: {
		struct drm_pvr_dev_query_gpu_info info = {
			.gpu_id = FUGU_G6430_BVNC_PACKED,
			.num_phantoms = G6430_NUM_PHANTOMS,
		};

		if (!args->pointer) {
			args->size = sizeof(info);
			return 0;
		}
		if (args->size < sizeof(info))
			return -EINVAL;
		if (copy_to_user(uptr, &info, sizeof(info)))
			return -EFAULT;
		args->size = sizeof(info);
		return 0;
	}

	case DRM_PVR_DEV_QUERY_RUNTIME_INFO_GET: {
		struct drm_pvr_dev_query_runtime_info rt = {
			.free_list_min_pages = G6430_FL_MIN_PAGES,
			.free_list_max_pages = G6430_FL_MAX_PAGES,
			.common_store_alloc_region_size = G6430_COMMON_STORE_ALLOC_SIZE,
			.common_store_partition_space_size = G6430_PARTITION_SPACE_SIZE,
			.max_coeffs = G6430_MAX_COEFFS,
			.cdm_max_local_mem_size_regs = G6430_CDM_MAX_LOCAL_MEM_REGS,
		};

		if (!args->pointer) {
			args->size = sizeof(rt);
			return 0;
		}
		if (args->size < sizeof(rt))
			return -EINVAL;
		if (copy_to_user(uptr, &rt, sizeof(rt)))
			return -EFAULT;
		args->size = sizeof(rt);
		return 0;
	}

	case DRM_PVR_DEV_QUERY_QUIRKS_GET: {
		struct drm_pvr_dev_query_quirks q = { 0 };

		if (!args->pointer) {
			args->size = sizeof(q);
			return 0;
		}
		if (args->size < sizeof(q))
			return -EINVAL;
		if (copy_from_user(&q, uptr, sizeof(q)))
			return -EFAULT;
		q.count = 0;
		q.musthave_count = 0;
		if (copy_to_user(uptr, &q, sizeof(q)))
			return -EFAULT;
		args->size = sizeof(q);
		return 0;
	}

	case DRM_PVR_DEV_QUERY_ENHANCEMENTS_GET: {
		struct drm_pvr_dev_query_enhancements e = { 0 };

		if (!args->pointer) {
			args->size = sizeof(e);
			return 0;
		}
		if (args->size < sizeof(e))
			return -EINVAL;
		if (copy_from_user(&e, uptr, sizeof(e)))
			return -EFAULT;
		e.count = 0;
		if (copy_to_user(uptr, &e, sizeof(e)))
			return -EFAULT;
		args->size = sizeof(e);
		return 0;
	}

	case DRM_PVR_DEV_QUERY_HEAP_INFO_GET: {
		struct drm_pvr_dev_query_heap_info h = { 0 };
		u32 i, stride;

		if (!args->pointer) {
			args->size = sizeof(h);
			return 0;
		}
		if (args->size < sizeof(h))
			return -EINVAL;
		if (copy_from_user(&h, uptr, sizeof(h)))
			return -EFAULT;

		if (!h.heaps.array) {
			h.heaps.count = DRM_PVR_HEAP_COUNT;
			h.heaps.stride = sizeof(struct drm_pvr_heap);
		} else {
			if (h.heaps.count < DRM_PVR_HEAP_COUNT)
				return -E2BIG;
			stride = h.heaps.stride ? h.heaps.stride : sizeof(struct drm_pvr_heap);
			for (i = 0; i < DRM_PVR_HEAP_COUNT; i++) {
				if (copy_to_user(u64_to_user_ptr(h.heaps.array + (u64)i * stride),
						 &fugu_pvr_heaps[i],
						 min_t(u32, stride, sizeof(struct drm_pvr_heap))))
					return -EFAULT;
			}
			h.heaps.count = DRM_PVR_HEAP_COUNT;
		}
		if (copy_to_user(uptr, &h, sizeof(h)))
			return -EFAULT;
		args->size = sizeof(h);
		return 0;
	}

	case DRM_PVR_DEV_QUERY_STATIC_DATA_AREAS_GET: {
		struct drm_pvr_dev_query_static_data_areas s = { 0 };
		u32 cnt = ARRAY_SIZE(fugu_pvr_static_areas);
		u32 i, stride;

		if (!args->pointer) {
			args->size = sizeof(s);
			return 0;
		}
		if (args->size < sizeof(s))
			return -EINVAL;
		if (copy_from_user(&s, uptr, sizeof(s)))
			return -EFAULT;

		if (!s.static_data_areas.array) {
			s.static_data_areas.count = cnt;
			s.static_data_areas.stride = sizeof(struct drm_pvr_static_data_area);
		} else {
			if (s.static_data_areas.count < cnt)
				return -E2BIG;
			stride = s.static_data_areas.stride ?
				 s.static_data_areas.stride :
				 sizeof(struct drm_pvr_static_data_area);
			for (i = 0; i < cnt; i++) {
				if (copy_to_user(u64_to_user_ptr(s.static_data_areas.array +
								 (u64)i * stride),
						 &fugu_pvr_static_areas[i],
						 min_t(u32, stride,
						       sizeof(struct drm_pvr_static_data_area))))
					return -EFAULT;
			}
			s.static_data_areas.count = cnt;
		}
		if (copy_to_user(uptr, &s, sizeof(s)))
			return -EFAULT;
		args->size = sizeof(s);
		return 0;
	}

	case DRM_PVR_DEV_QUERY_FW_INFO_GET: {
		struct fugu_drm_pvr_dev_query_fw_info fw = {
			.major_version = 1U,
			.minor_version = 1U,
		};

		if (!args->pointer) {
			args->size = sizeof(fw);
			return 0;
		}
		if (args->size < sizeof(fw))
			return -EINVAL;
		if (copy_to_user(uptr, &fw, sizeof(fw)))
			return -EFAULT;
		args->size = sizeof(fw);
		return 0;
	}

	default:
		return -EINVAL;
	}
}

/*
 * IOCTL 0x01 & 0x02: CREATE_BO & GET_BO_MMAP_OFFSET
 */
int fugu_pvr_ioctl_create_bo(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct drm_pvr_ioctl_create_bo_args *args = data;
	struct drm_gem_shmem_object *shmem;
	struct fugu_gem_object *fbo;
	u64 size;
	u32 i, npages;
	int ret;

	if (!args->size || args->_padding_c || (args->flags & ~DRM_PVR_BO_FLAGS_MASK))
		return -EINVAL;

	size = PAGE_ALIGN(args->size);
	if (size > (256ULL << 20))
		return -EINVAL;

	shmem = drm_gem_shmem_create(dev, size);
	if (IS_ERR(shmem))
		return PTR_ERR(shmem);

	fbo = container_of(shmem, struct fugu_gem_object, base);
	/* Always map WC on non-coherent Intel Moorefield so CPU<->GPU sees coherent DRAM */
	shmem->map_wc = true;
	fbo->pvr_flags = args->flags;

	ret = drm_gem_shmem_pin(shmem);
	if (ret) {
		drm_gem_object_put(&shmem->base);
		return ret;
	}
	fbo->gpu_pinned = true;
	npages = size >> PAGE_SHIFT;
	fbo->npages = npages;

	/* drm_gem_shmem_pin() already calls set_pages_array_wc() when map_wc is set */
	(void)i;
	wmb();

	ret = drm_gem_handle_create(file, &shmem->base, &args->handle);
	drm_gem_object_put(&shmem->base);
	if (ret)
		return ret;

	args->size = size;
	return 0;
}

int fugu_pvr_ioctl_get_bo_mmap_offset(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct drm_pvr_ioctl_get_bo_mmap_offset_args *args = data;
	struct drm_gem_object *obj;
	int ret;

	(void)dev;
	if (args->_padding_4)
		return -EINVAL;

	obj = drm_gem_object_lookup(file, args->handle);
	if (!obj)
		return -ENOENT;

	ret = drm_gem_create_mmap_offset(obj);
	if (!ret) {
		to_fugu_gem_obj(obj)->cpu_mapped = true;
		args->offset = drm_vma_node_offset_addr(&obj->vma_node);
	}

	drm_gem_object_put(obj);
	return ret;
}

/*
 * IOCTL 0x03..0x06: VM Contexts & 40-Bit BIF MMU Map/Unmap
 */
int fugu_pvr_ioctl_create_vm_context(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_create_vm_context_args *args = data;
	struct fugu_rgx_device *fdev = to_fugu_dev(dev);
	struct fugu_pvr_vm_ctx *vm;
	u32 *pc;
	u64 *pd, *pt;
	int ret;

	if (args->_padding_4)
		return -EINVAL;

	vm = kzalloc(sizeof(*vm), GFP_KERNEL);
	if (!vm)
		return -ENOMEM;

	kref_init(&vm->ref);
	vm->fdev = fdev;
	mutex_init(&vm->lock);
	INIT_LIST_HEAD(&vm->vmas);

	vm->pc_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	vm->zero_pd_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	vm->zero_pt_page = alloc_page(GFP_KERNEL | __GFP_ZERO | __GFP_DMA32);
	vm->pt_pages = kcalloc(1024U, sizeof(struct page **), GFP_KERNEL);
	if (!vm->pc_page || !vm->zero_pd_page || !vm->zero_pt_page || !vm->pt_pages) {
		fugu_pvr_vm_ctx_put(vm);
		return -ENOMEM;
	}

	/* Guard VA 0x0 with the driver's scratch fence page (matching PC0) */
	vm->pd_pages[0] = vm->zero_pd_page;
	pc = page_address(vm->pc_page);
	pd = page_address(vm->zero_pd_page);
	pt = page_address(vm->zero_pt_page);
	pc[0] = ((u32)(page_to_phys(vm->zero_pd_page) >> 12) << 4) | RGX_MMU_PCE_VALID;
	pd[0] = (page_to_phys(vm->zero_pt_page) & 0x000000FFFFFFF000ULL) | RGX_MMU_PDE_VALID;
	pt[0] = ((fdev->csb_dma + FUGU_CSB_FENCE_OFF) & 0x000000FFFFFFF000ULL) |
		RGX_MMU_PTE_VALID;
	clflush_cache_range(pc, PAGE_SIZE);
	clflush_cache_range(pd, PAGE_SIZE);
	clflush_cache_range(pt, PAGE_SIZE);
	wmb();

	ret = xa_alloc(&pf->vm_ctx_handles, &args->handle, vm, xa_limit_32b, GFP_KERNEL);
	if (ret) {
		fugu_pvr_vm_ctx_put(vm);
		return ret;
	}
	return 0;
}

int fugu_pvr_ioctl_destroy_vm_context(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_destroy_vm_context_args *args = data;
	struct fugu_pvr_vm_ctx *vm;

	(void)dev;
	if (args->_padding_4)
		return -EINVAL;

	vm = xa_erase(&pf->vm_ctx_handles, args->handle);
	if (!vm)
		return -EINVAL;
	fugu_pvr_vm_ctx_put(vm);
	return 0;
}

int fugu_pvr_ioctl_vm_map(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_vm_map_args *args = data;
	struct fugu_pvr_vm_ctx *vm;
	struct drm_gem_object *obj;
	struct fugu_gem_object *fbo;
	struct fugu_pvr_vma *vma;
	u64 pte_flags = RGX_MMU_PTE_VALID;
	int ret;

	(void)dev;
	if (args->_padding_14 || args->flags || !args->size ||
	    (args->device_addr & ~PAGE_MASK) || (args->offset & ~PAGE_MASK) ||
	    (args->size & ~PAGE_MASK))
		return -EINVAL;

	vm = fugu_pvr_vm_ctx_lookup(pf, args->vm_context_handle);
	if (!vm)
		return -EINVAL;

	obj = drm_gem_object_lookup(file, args->handle);
	if (!obj) {
		fugu_pvr_vm_ctx_put(vm);
		return -ENOENT;
	}

	if (args->offset > obj->size || args->size > obj->size - args->offset) {
		drm_gem_object_put(obj);
		fugu_pvr_vm_ctx_put(vm);
		return -EINVAL;
	}

	fbo = to_fugu_gem_obj(obj);
	if (fbo->pvr_flags & DRM_PVR_BO_BYPASS_DEVICE_CACHE)
		pte_flags |= RGX_MMU_PTE_SLC_BYPASS;

	vma = kzalloc(sizeof(*vma), GFP_KERNEL);
	if (!vma) {
		drm_gem_object_put(obj);
		fugu_pvr_vm_ctx_put(vm);
		return -ENOMEM;
	}

	mutex_lock(&vm->lock);
	ret = fugu_pvr_vm_map_pages_locked(vm, obj, args->device_addr,
					   args->offset, args->size, pte_flags);
	if (!ret) {
		vma->obj = obj; /* transfers lookup ref */
		vma->device_addr = args->device_addr;
		vma->bo_offset = args->offset;
		vma->size = args->size;
		vma->flags = args->flags;
		list_add_tail(&vma->node, &vm->vmas);
	}
	mutex_unlock(&vm->lock);

	if (ret) {
		kfree(vma);
		drm_gem_object_put(obj);
	}
	fugu_pvr_vm_ctx_put(vm);
	return ret;
}

int fugu_pvr_ioctl_vm_unmap(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_vm_unmap_args *args = data;
	struct fugu_pvr_vm_ctx *vm;
	struct fugu_pvr_vma *vma, *tmp;
	u64 u_start, u_end;

	(void)dev;
	if (args->_padding_4 || !args->size ||
	    (args->device_addr & ~PAGE_MASK) || (args->size & ~PAGE_MASK))
		return -EINVAL;

	u_start = args->device_addr;
	u_end = args->device_addr + args->size;
	if (u_end < u_start)
		return -EINVAL;

	vm = fugu_pvr_vm_ctx_lookup(pf, args->vm_context_handle);
	if (!vm)
		return -EINVAL;

	mutex_lock(&vm->lock);
	fugu_pvr_vm_unmap_range_locked(vm, args->device_addr, args->size);
	list_for_each_entry_safe(vma, tmp, &vm->vmas, node) {
		u64 v_start = vma->device_addr;
		u64 v_end = vma->device_addr + vma->size;

		if (u_end <= v_start || u_start >= v_end)
			continue;

		if (u_start <= v_start && u_end >= v_end) {
			/* Full unmap */
			list_del(&vma->node);
			drm_gem_object_put(vma->obj);
			kfree(vma);
		} else if (u_start <= v_start) {
			/* Prefix unmap */
			u64 delta = u_end - v_start;

			vma->device_addr = u_end;
			vma->bo_offset += delta;
			vma->size = v_end - u_end;
		} else if (u_end >= v_end) {
			/* Suffix unmap */
			vma->size = u_start - v_start;
		} else {
			/* Middle hole split */
			struct fugu_pvr_vma *right = kzalloc(sizeof(*right), GFP_KERNEL);

			vma->size = u_start - v_start;
			if (right) {
				drm_gem_object_get(vma->obj);
				right->obj = vma->obj;
				right->device_addr = u_end;
				right->bo_offset = vma->bo_offset + (u_end - v_start);
				right->size = v_end - u_end;
				right->flags = vma->flags;
				list_add(&right->node, &vma->node);
			}
		}
	}
	mutex_unlock(&vm->lock);

	fugu_pvr_vm_ctx_put(vm);
	return 0;
}

/*
 * IOCTL 0x07 & 0x08: CREATE_CONTEXT & DESTROY_CONTEXT
 */
int fugu_pvr_ioctl_create_context(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_create_context_args *args = data;
	struct fugu_pvr_vm_ctx *vm;
	struct fugu_pvr_ctx *ctx;
	u8 *kstream = NULL;
	int ret = 0;

	if (args->flags)
		return -EINVAL;
	if (args->type > DRM_PVR_CTX_TYPE_TRANSFER_FRAG)
		return -EINVAL;

	vm = fugu_pvr_vm_ctx_lookup(pf, args->vm_context_handle);
	if (!vm)
		return -EINVAL;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx) {
		fugu_pvr_vm_ctx_put(vm);
		return -ENOMEM;
	}
	kref_init(&ctx->ref);
	ctx->fdev = to_fugu_dev(dev);
	ctx->vm_ctx = vm; /* steals lookup ref */
	ctx->type = args->type;
	ctx->callstack_addr = args->callstack_addr;

	if (args->static_context_state && args->static_context_state_len) {
		struct fugu_stream_reader sr;

		if (args->static_context_state_len > 4096U) {
			ret = -EINVAL;
			goto err_put;
		}
		kstream = memdup_user(u64_to_user_ptr(args->static_context_state),
				      args->static_context_state_len);
		if (IS_ERR(kstream)) {
			ret = PTR_ERR(kstream);
			kstream = NULL;
			goto err_put;
		}
		ret = sr_init(&sr, kstream, args->static_context_state_len, NULL);
		if (ret)
			goto err_put;

		if (args->type == DRM_PVR_CTX_TYPE_COMPUTE) {
			ret |= sr_u64(&sr, &ctx->cdm_context_pds0);
			ret |= sr_u64(&sr, &ctx->cdm_context_pds1);
			ret |= sr_u64(&sr, &ctx->cdm_terminate_pds0);
			ret |= sr_u64(&sr, &ctx->cdm_terminate_pds1);
			ret |= sr_u64(&sr, &ctx->cdm_resume_pds0);
		} else if (args->type == DRM_PVR_CTX_TYPE_RENDER) {
			ret |= sr_u64(&sr, &ctx->vdm_context_state_base);
			ret |= sr_u64(&sr, &ctx->vdm_context_state_resume);
			ret |= sr_u64(&sr, &ctx->ta_context_state_base);
		}
		if (ret)
			goto err_put;
	}

	kfree(kstream);
	ret = xa_alloc(&pf->ctx_handles, &args->handle, ctx, xa_limit_32b, GFP_KERNEL);
	if (ret) {
		fugu_pvr_ctx_put(ctx);
		return ret;
	}
	return 0;

err_put:
	kfree(kstream);
	fugu_pvr_ctx_put(ctx);
	return ret;
}

int fugu_pvr_ioctl_destroy_context(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_destroy_context_args *args = data;
	struct fugu_pvr_ctx *ctx;

	(void)dev;
	if (args->_padding_4)
		return -EINVAL;

	ctx = xa_erase(&pf->ctx_handles, args->handle);
	if (!ctx)
		return -EINVAL;
	fugu_pvr_ctx_put(ctx);
	return 0;
}

/*
 * IOCTL 0x09 & 0x0A: CREATE_FREE_LIST & DESTROY_FREE_LIST
 */
int fugu_pvr_ioctl_create_free_list(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_create_free_list_args *args = data;
	struct fugu_pvr_vm_ctx *vm;
	struct fugu_pvr_free_list *fl;
	struct drm_gem_object *fl_bo = NULL;
	u64 fl_bo_off = 0;
	int ret;

	if (!args->initial_num_pages || args->initial_num_pages > args->max_num_pages ||
	    args->max_num_pages > G6430_FL_MAX_PAGES)
		return -EINVAL;

	vm = fugu_pvr_vm_ctx_lookup(pf, args->vm_context_handle);
	if (!vm)
		return -EINVAL;

	ret = fugu_pvr_vm_find_bo(vm, args->free_list_gpu_addr, &fl_bo, &fl_bo_off);
	if (ret) {
		fugu_pvr_vm_ctx_put(vm);
		return -EINVAL;
	}

	fl = kzalloc(sizeof(*fl), GFP_KERNEL);
	if (!fl) {
		drm_gem_object_put(fl_bo);
		fugu_pvr_vm_ctx_put(vm);
		return -ENOMEM;
	}

	kref_init(&fl->ref);
	fl->fdev = to_fugu_dev(dev);
	fl->vm_ctx = vm; /* steals ref */
	mutex_init(&fl->lock);
	INIT_LIST_HEAD(&fl->blocks);
	fl->fl_bo = fl_bo; /* steals ref */
	fl->fl_bo_offset = fl_bo_off;
	fl->free_list_gpu_addr = args->free_list_gpu_addr;
	fl->initial_num_pages = args->initial_num_pages;
	fl->max_num_pages = args->max_num_pages;
	fl->grow_num_pages = args->grow_num_pages;
	fl->grow_threshold = args->grow_threshold;

	mutex_lock(&fl->lock);
	ret = fugu_pvr_fl_append_pages_locked(fl, args->initial_num_pages);
	mutex_unlock(&fl->lock);
	if (ret) {
		fugu_pvr_fl_put(fl);
		return ret;
	}

	ret = xa_alloc(&pf->fl_handles, &args->handle, fl, xa_limit_32b, GFP_KERNEL);
	if (ret) {
		fugu_pvr_fl_put(fl);
		return ret;
	}
	return 0;
}

int fugu_pvr_ioctl_destroy_free_list(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_destroy_free_list_args *args = data;
	struct fugu_pvr_free_list *fl;

	(void)dev;
	if (args->_padding_4)
		return -EINVAL;

	fl = xa_erase(&pf->fl_handles, args->handle);
	if (!fl)
		return -EINVAL;
	fugu_pvr_fl_put(fl);
	return 0;
}

/*
 * IOCTL 0x0B & 0x0C: CREATE_HWRT_DATASET & DESTROY_HWRT_DATASET
 */
int fugu_pvr_ioctl_create_hwrt_dataset(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_create_hwrt_dataset_args *args = data;
	struct fugu_pvr_hwrt_dataset *hwrt;
	u32 num_tiles_x, num_tiles_y;
	u32 mtile_x[3], mtile_y[3], isp_mx, isp_my;
	u32 te_aa = 0;
	int ret;

	if (!args->width || !args->height || !args->samples || !args->layers)
		return -EINVAL;

	hwrt = kzalloc(sizeof(*hwrt), GFP_KERNEL);
	if (!hwrt)
		return -ENOMEM;

	kref_init(&hwrt->ref);
	hwrt->fdev = to_fugu_dev(dev);

	hwrt->free_lists[0] = fugu_pvr_fl_lookup(pf, args->free_list_handles[0]);
	hwrt->free_lists[1] = fugu_pvr_fl_lookup(pf, args->free_list_handles[1]);
	if (!hwrt->free_lists[0] || !hwrt->free_lists[1]) {
		fugu_pvr_hwrt_put(hwrt);
		return -EINVAL;
	}

	hwrt->tpc_dev_addr = args->geom_data_args.tpc_dev_addr;
	hwrt->tpc_size = args->geom_data_args.tpc_size;
	hwrt->tpc_stride = args->geom_data_args.tpc_stride;
	hwrt->vheap_table_dev_addr = args->geom_data_args.vheap_table_dev_addr;
	hwrt->rtc_dev_addr = args->geom_data_args.rtc_dev_addr;
	hwrt->rt_data[0] = args->rt_data_args[0];
	hwrt->rt_data[1] = args->rt_data_args[1];
	hwrt->width = args->width;
	hwrt->height = args->height;
	hwrt->samples = args->samples;
	hwrt->layers = args->layers;

	/* Exact 16-macrotile Series 6 Rogue tiling calculation (32x32 tiles) */
	num_tiles_x = DIV_ROUND_UP(args->width, G6430_TILE_SIZE_X);
	num_tiles_y = DIV_ROUND_UP(args->height, G6430_TILE_SIZE_Y);
	mtile_x[0] = round_up(DIV_ROUND_UP(num_tiles_x, 4U), 4U);
	mtile_y[0] = round_up(DIV_ROUND_UP(num_tiles_y, 4U), 4U);
	mtile_x[1] = mtile_x[0] * 2U;
	mtile_y[1] = mtile_y[0] * 2U;
	mtile_x[2] = mtile_x[0] * 3U;
	mtile_y[2] = mtile_y[0] * 3U;

	hwrt->mtile_stride = mtile_x[0] * mtile_y[0];
	hwrt->region_header_size = args->region_header_size;
	hwrt->te_mtile1 = ((mtile_x[0] & 0x1FFU) << 18) |
			  ((mtile_x[1] & 0x1FFU) << 9) |
			  (mtile_x[2] & 0x1FFU);
	hwrt->te_mtile2 = ((mtile_y[0] & 0x1FFU) << 18) |
			  ((mtile_y[1] & 0x1FFU) << 9) |
			  (mtile_y[2] & 0x1FFU);
	hwrt->te_screen = (((num_tiles_y - 1U) & 0x1FFU) << 12) |
			  ((num_tiles_x - 1U) & 0x1FFU);
	hwrt->ppp_screen = (((args->height - 1U) & 0x7FFFU) << 16) |
			   ((args->width - 1U) & 0x7FFFU);

	/* G6430 has isp_samples_per_pixel = 1 */
	isp_mx = mtile_x[0];
	isp_my = mtile_y[0];
	if (args->samples >= 4U) {
		isp_mx <<= 1;
		te_aa |= BIT(1); /* TE_AA_X */
	}
	if (args->samples >= 2U) {
		isp_my <<= 1;
		te_aa |= BIT(2); /* TE_AA_Y */
	}
	hwrt->te_aa = te_aa;
	hwrt->isp_mtile_size = ((isp_mx & 0x3FFU) << 16) | (isp_my & 0x3FFU);
	hwrt->multi_sample_ctl = fugu_compute_multisamplectl(args->samples, false);
	hwrt->flipped_multi_sample_ctl = fugu_compute_multisamplectl(args->samples, true);

	ret = xa_alloc(&pf->hwrt_handles, &args->handle, hwrt, xa_limit_32b, GFP_KERNEL);
	if (ret) {
		fugu_pvr_hwrt_put(hwrt);
		return ret;
	}
	return 0;
}

int fugu_pvr_ioctl_destroy_hwrt_dataset(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_destroy_hwrt_dataset_args *args = data;
	struct fugu_pvr_hwrt_dataset *hwrt;

	(void)dev;
	if (args->_padding_4)
		return -EINVAL;

	hwrt = xa_erase(&pf->hwrt_handles, args->handle);
	if (!hwrt)
		return -EINVAL;
	fugu_pvr_hwrt_put(hwrt);
	return 0;
}

/*
 * Syncobj Wait / Signal Helpers
 */
static int fugu_pvr_process_sync_ops(struct drm_file *file,
				     const struct drm_pvr_obj_array *arr,
				     bool is_signal)
{
	u32 i, stride;

	if (!arr->count)
		return 0;
	if (arr->count > 256U || !arr->array)
		return -EINVAL;

	stride = arr->stride ? arr->stride : sizeof(struct drm_pvr_sync_op);
	for (i = 0; i < arr->count; i++) {
		struct drm_pvr_sync_op op = { 0 };
		bool op_sig;

		if (copy_from_user(&op,
				   u64_to_user_ptr(arr->array + (u64)i * stride),
				   min_t(u32, stride, sizeof(op))))
			return -EFAULT;

		op_sig = !!(op.flags & DRM_PVR_SYNC_OP_FLAG_SIGNAL);
		if (op_sig != is_signal)
			continue;

		if (!is_signal) {
			struct dma_fence *fence = NULL;
			u64 point = ((op.flags & DRM_PVR_SYNC_OP_FLAG_HANDLE_TYPE_MASK) ==
				     DRM_PVR_SYNC_OP_FLAG_HANDLE_TYPE_TIMELINE_SYNCOBJ) ?
				    op.value : 0ULL;
			int ret;

			ret = drm_syncobj_find_fence(file, op.handle, point, 0, &fence);
			if (ret == 0 && fence) {
				if (!dma_fence_is_signaled(fence))
					(void)dma_fence_wait_timeout(fence, true,
								     msecs_to_jiffies(3000));
				dma_fence_put(fence);
			}
		} else {
			struct drm_syncobj *syncobj = drm_syncobj_find(file, op.handle);
			struct dma_fence *stub;

			if (!syncobj)
				return -ENOENT;

			stub = dma_fence_get_stub();
			if ((op.flags & DRM_PVR_SYNC_OP_FLAG_HANDLE_TYPE_MASK) ==
			    DRM_PVR_SYNC_OP_FLAG_HANDLE_TYPE_TIMELINE_SYNCOBJ &&
			    op.value != 0ULL) {
				struct dma_fence_chain *chain = dma_fence_chain_alloc();

				if (chain)
					drm_syncobj_add_point(syncobj, chain, stub, op.value);
				else
					drm_syncobj_replace_fence(syncobj, stub);
			} else {
				drm_syncobj_replace_fence(syncobj, stub);
			}
			dma_fence_put(stub);
			drm_syncobj_put(syncobj);
		}
	}
	return 0;
}

static void fugu_pvr_flush_cpu_mapped_bos(struct fugu_pvr_vm_ctx *vm)
{
	struct fugu_pvr_vma *vma;

	/*
	 * Write-combined (map_wc) BOs bypass CPU L1/L2 caches on both reads
	 * and writes; only a memory barrier is needed to drain WC store
	 * buffers. Only WB-mapped BOs (e.g. non-WC imports) require clflush.
	 */
	mutex_lock(&vm->lock);
	list_for_each_entry(vma, &vm->vmas, node) {
		struct fugu_gem_object *fbo = to_fugu_gem_obj(vma->obj);
		struct drm_gem_shmem_object *shmem = &fbo->base;
		u32 first_pg = (u32)(vma->bo_offset >> PAGE_SHIFT);
		u32 num_pg = (u32)(vma->size >> PAGE_SHIFT);

		if (shmem->map_wc || fbo->wc_pat)
			continue;

		if (shmem->pages) {
			u32 max_pg = (u32)(shmem->base.size >> PAGE_SHIFT);
			u32 end_pg = min_t(u32, max_pg, first_pg + num_pg);
			u32 p;

			for (p = first_pg; p < end_pg; p++)
				clflush_cache_range(page_address(shmem->pages[p]), PAGE_SIZE);
		} else if (shmem->sgt) {
			struct sg_page_iter piter;
			u32 count = 0;

			for_each_sgtable_page(shmem->sgt, &piter, first_pg) {
				struct page *pg = sg_page_iter_page(&piter);

				clflush_cache_range(page_address(pg), PAGE_SIZE);
				if (++count >= num_pg)
					break;
			}
		}
	}
	mutex_unlock(&vm->lock);
	mb();
}

/*
 * Job Dispatchers (Compute, Transfer TQ_3D, Geometry TA, Fragment 3D)
 */

static int fugu_pvr_exec_compute(struct fugu_rgx_device *fdev,
				 struct fugu_pvr_ctx *ctx,
				 const u8 *stream, u32 stream_len)
{
	struct fugu_stream_reader sr;
	u64 tpu_border = 0, cdm_base = 0, cdm_ctx_base = 0;
	u32 cdm_resume_pds1 = 0;
	int ret;

	ret = sr_init(&sr, stream, stream_len, NULL);
	if (ret)
		return ret;

	/* Exact field order for G6430 (no CDM_USER_MODE_QUEUE / MORTON / CLUSTER_GROUPING) */
	ret |= sr_u64(&sr, &tpu_border);
	ret |= sr_u64(&sr, &cdm_base);
	ret |= sr_u64(&sr, &cdm_ctx_base);
	ret |= sr_u32(&sr, &cdm_resume_pds1);
	if (ret)
		return ret;

	mutex_lock(&fdev->hw_lock);
	memset(&fdev->job->u.cdm, 0, sizeof(fdev->job->u.cdm));
	fdev->job->u.cdm.pc_phys = page_to_phys(ctx->vm_ctx->pc_page);
	fdev->job->u.cdm.cdm_ctrl_stream_base = cdm_base;
	fdev->job->u.cdm.tpu_border_colour_table = tpu_border;
	fdev->job->u.cdm.cdm_context_state_base = cdm_ctx_base;
	fdev->job->u.cdm.cdm_context_pds0 = ctx->cdm_context_pds0;
	fdev->job->u.cdm.cdm_context_pds1 = ctx->cdm_context_pds1;
	fdev->job->u.cdm.cdm_terminate_pds0 = ctx->cdm_terminate_pds0;
	fdev->job->u.cdm.cdm_terminate_pds1 = ctx->cdm_terminate_pds1;
	wmb();

	ret = fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_CDM_EXEC, 0ULL, 0U, 0U);
	mutex_unlock(&fdev->hw_lock);
	return ret;
}

static int fugu_pvr_exec_transfer(struct fugu_rgx_device *fdev,
				  struct fugu_pvr_ctx *ctx,
				  const u8 *stream, u32 stream_len)
{
	struct fugu_stream_reader sr;
	u64 pds0 = 0, pds1 = 0, pds3 = 0, mtile_base = 0;
	u64 pbe_raw[3][3] = { { 0 } };
	u32 bgobjvals = 0, px_out = 0, clr[4] = { 0 };
	u32 mtile_sz = 0, origin = 0, isp_ctl = 0, isp_aa = 0;
	u32 ev_info = 0, ev_code = 0, ev_data = 0, isp_render = 0, isp_rgn = 0;
	int n, ret;

	ret = sr_init(&sr, stream, stream_len, NULL);
	if (ret)
		return ret;

	ret |= sr_u64(&sr, &pds0);
	ret |= sr_u64(&sr, &pds1);
	ret |= sr_u64(&sr, &pds3);
	ret |= sr_u64(&sr, &mtile_base);
	ret |= sr_get(&sr, pbe_raw, sizeof(pbe_raw), sizeof(u64));
	ret |= sr_u32(&sr, &bgobjvals);
	ret |= sr_u32(&sr, &px_out);
	ret |= sr_u32(&sr, &clr[0]);
	ret |= sr_u32(&sr, &clr[1]);
	ret |= sr_u32(&sr, &clr[2]);
	ret |= sr_u32(&sr, &clr[3]);
	ret |= sr_u32(&sr, &mtile_sz);
	ret |= sr_u32(&sr, &origin);
	ret |= sr_u32(&sr, &isp_ctl);
	ret |= sr_u32(&sr, &isp_aa);
	ret |= sr_u32(&sr, &ev_info);
	ret |= sr_u32(&sr, &ev_code);
	ret |= sr_u32(&sr, &ev_data);
	ret |= sr_u32(&sr, &isp_render);
	ret |= sr_u32(&sr, &isp_rgn);
	if (ret)
		return ret;

	mutex_lock(&fdev->hw_lock);
	memset(&fdev->job->u.tq3d, 0, sizeof(fdev->job->u.tq3d));
	fdev->job->u.tq3d.pc_phys = page_to_phys(ctx->vm_ctx->pc_page);
	fdev->job->u.tq3d.pds_bgnd0_base = pds0;
	fdev->job->u.tq3d.pds_bgnd1_base = pds1;
	fdev->job->u.tq3d.pds_bgnd3_sizeinfo = pds3;
	fdev->job->u.tq3d.isp_mtile_base = mtile_base;
	for (n = 0; n < 3; n++) {
		fdev->job->u.tq3d.pbe_word[n][0] = pbe_raw[n][0];
		fdev->job->u.tq3d.pbe_word[n][1] = pbe_raw[n][1];
	}
	fdev->job->u.tq3d.isp_bgobjvals = bgobjvals;
	fdev->job->u.tq3d.usc_pixel_output_ctrl = px_out;
	for (n = 0; n < 4; n++)
		fdev->job->u.tq3d.usc_clear_register[n] = clr[n];
	fdev->job->u.tq3d.isp_mtile_size = mtile_sz;
	fdev->job->u.tq3d.isp_render_origin = origin;
	fdev->job->u.tq3d.isp_ctl = isp_ctl;
	fdev->job->u.tq3d.isp_aa = isp_aa;
	fdev->job->u.tq3d.event_pixel_pds_info = ev_info;
	fdev->job->u.tq3d.event_pixel_pds_code = ev_code;
	fdev->job->u.tq3d.event_pixel_pds_data = ev_data;
	fdev->job->u.tq3d.isp_render = isp_render;
	fdev->job->u.tq3d.isp_rgn = isp_rgn;
	wmb();

	ret = fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_TQ3D_EXEC, 0ULL, 0U, 0U);
	mutex_unlock(&fdev->hw_lock);
	return ret;
}

static int fugu_pvr_exec_geometry(struct fugu_rgx_device *fdev,
				  struct fugu_pvr_ctx *ctx,
				  struct fugu_pvr_hwrt_dataset *hwrt,
				  u32 rt_idx, u32 job_flags,
				  const u8 *stream, u32 stream_len)
{
	struct fugu_stream_reader sr;
	struct fugu_pvr_free_list *lfl = hwrt->free_lists[0];
	struct fugu_pvr_free_list *gfl = hwrt->free_lists[1];
	u64 vdm_base = 0, tpu_border = 0;
	u32 ppp_ctrl = 0, te_psg = 0, resume_task0_sz = 0, view_idx = 0;
	bool first_kick = !!(job_flags & DRM_PVR_SUBMIT_JOB_GEOM_CMD_FIRST);
	int ret;

	if (rt_idx >= 2U)
		return -EINVAL;

	ret = sr_init(&sr, stream, stream_len, NULL);
	if (ret)
		return ret;

	ret |= sr_u64(&sr, &vdm_base);
	ret |= sr_u64(&sr, &tpu_border);
	ret |= sr_u32(&sr, &ppp_ctrl);
	ret |= sr_u32(&sr, &te_psg);
	ret |= sr_u32(&sr, &resume_task0_sz);
	ret |= sr_u32(&sr, &view_idx);
	if (ret)
		return ret;

	mutex_lock(&fdev->hw_lock);
	memset(&fdev->job->u.geom, 0, sizeof(fdev->job->u.geom));
	fdev->job->u.geom.pc_phys = page_to_phys(ctx->vm_ctx->pc_page);
	fdev->job->u.geom.first_kick = first_kick ? 1U : 0U;
	fdev->job->u.geom.vdm_ctrl_stream_base = vdm_base;
	fdev->job->u.geom.vdm_call_stack_pointer = ctx->callstack_addr;
	fdev->job->u.geom.vdm_context_state_base = ctx->vdm_context_state_base;
	fdev->job->u.geom.ta_context_state_base = ctx->ta_context_state_base;
	fdev->job->u.geom.ta_rtc_addr = hwrt->rtc_dev_addr;
	fdev->job->u.geom.tpu_border_colour_table = tpu_border;
	fdev->job->u.geom.te_aa = hwrt->te_aa;
	fdev->job->u.geom.te_mtile1 = hwrt->te_mtile1;
	fdev->job->u.geom.te_mtile2 = hwrt->te_mtile2;
	fdev->job->u.geom.te_screen = hwrt->te_screen;
	fdev->job->u.geom.mtile_stride = hwrt->mtile_stride;
	fdev->job->u.geom.te_psg = te_psg;
	fdev->job->u.geom.te_psgregion_addr = hwrt->rt_data[rt_idx].region_header_dev_addr;
	fdev->job->u.geom.te_tpc_addr = hwrt->tpc_dev_addr;
	fdev->job->u.geom.ppp_multisamplectl = hwrt->multi_sample_ctl;
	fdev->job->u.geom.ppp_flipped_multisamplectl = hwrt->flipped_multi_sample_ctl;
	fdev->job->u.geom.ppp_ctrl = ppp_ctrl;
	fdev->job->u.geom.ppp_screen = hwrt->ppp_screen;

	/* Populate PM context 0 state from freelists & HWRT */
	fdev->job->u.geom.pm.local_fl_base = lfl->active_base_va;
	fdev->job->u.geom.pm.local_fl_sp = lfl->live_sp;
	fdev->job->u.geom.pm.local_fl_pb_pages = lfl->pb_pages;
	fdev->job->u.geom.pm.local_fl_mmu_pages = lfl->mmu_pages;
	fdev->job->u.geom.pm.global_fl_base = gfl->active_base_va;
	fdev->job->u.geom.pm.global_fl_sp = gfl->live_sp;
	fdev->job->u.geom.pm.global_fl_pb_pages = gfl->pb_pages;
	fdev->job->u.geom.pm.global_fl_mmu_pages = gfl->mmu_pages;
	fdev->job->u.geom.pm.mtile_array_addr = hwrt->rt_data[rt_idx].macrotile_array_dev_addr;
	fdev->job->u.geom.pm.vheap_table_addr = hwrt->vheap_table_dev_addr;
	fdev->job->u.geom.pm.mlist_addr = hwrt->rt_data[rt_idx].pm_mlist_dev_addr;
	fdev->job->u.geom.pm.shared_pb = (lfl == gfl) ? 1U : 0U;
	wmb();

	ret = fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_GEOM_EXEC, 0ULL, 0U, 0U);

	/* Handle PM_OUT_OF_MEMORY by growing global freelist and resuming TA */
	while (ret == -EIO && READ_ONCE(fdev->sh->last_cmd_status) == OPEN_ROGUE_STS_PM_OOM) {
		u32 grow = gfl->grow_num_pages ? gfl->grow_num_pages : 128U;
		int gret;

		mutex_lock(&gfl->lock);
		gret = fugu_pvr_fl_append_pages_locked(gfl, grow);
		mutex_unlock(&gfl->lock);
		if (gret) {
			dev_err(fdev->drm.dev, "PM OOM: freelist grow failed (%d)\n", gret);
			ret = -ENOMEM;
			break;
		}
		fdev->job->u.geom.pm = fdev->job->pm_out;
		fdev->job->u.geom.pm.local_fl_base = lfl->active_base_va;
		fdev->job->u.geom.pm.global_fl_base = gfl->active_base_va;
		fdev->job->u.geom.pm.global_fl_sp += grow;
		fdev->job->u.geom.pm.mtile_array_addr = hwrt->rt_data[rt_idx].macrotile_array_dev_addr;
		fdev->job->u.geom.pm.vheap_table_addr = hwrt->vheap_table_dev_addr;
		fdev->job->u.geom.pm.mlist_addr = hwrt->rt_data[rt_idx].pm_mlist_dev_addr;
		wmb();
		ret = fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_GEOM_RESUME, 0ULL, 0U, 0U);
	}

	if (!ret) {
		/* Capture live PM ctx 0 state for the matching FRAG kick */
		hwrt->rt_pm_state[rt_idx] = fdev->job->pm_out;
		hwrt->rt_pm_state[rt_idx].local_fl_base = lfl->active_base_va;
		hwrt->rt_pm_state[rt_idx].global_fl_base = gfl->active_base_va;
		hwrt->rt_pm_state[rt_idx].mtile_array_addr = hwrt->rt_data[rt_idx].macrotile_array_dev_addr;
		hwrt->rt_pm_state[rt_idx].vheap_table_addr = hwrt->vheap_table_dev_addr;
		hwrt->rt_pm_state[rt_idx].mlist_addr = hwrt->rt_data[rt_idx].pm_mlist_dev_addr;
		hwrt->rt_pm_state[rt_idx].shared_pb = (lfl == gfl) ? 1U : 0U;
		lfl->live_sp = fdev->job->pm_out.local_fl_sp;
		lfl->pb_pages = fdev->job->pm_out.local_fl_pb_pages;
		lfl->mmu_pages = fdev->job->pm_out.local_fl_mmu_pages;
		gfl->live_sp = fdev->job->pm_out.global_fl_sp;
		gfl->pb_pages = fdev->job->pm_out.global_fl_pb_pages;
		gfl->mmu_pages = fdev->job->pm_out.global_fl_mmu_pages;
		hwrt->rt_has_geom[rt_idx] = true;
	}
	mutex_unlock(&fdev->hw_lock);
	return ret;
}

static int fugu_pvr_exec_fragment(struct fugu_rgx_device *fdev,
				  struct fugu_pvr_ctx *ctx,
				  struct fugu_pvr_hwrt_dataset *hwrt,
				  u32 rt_idx, u32 job_flags,
				  const u8 *stream, u32 stream_len)
{
	struct fugu_stream_reader sr;
	struct fugu_pvr_free_list *lfl = hwrt->free_lists[0];
	struct fugu_pvr_free_list *gfl = hwrt->free_lists[1];
	u64 scissor_base = 0, dbias_base = 0, oclqry_base = 0;
	u64 zlsctl = 0, zls_base = 0, sls_base = 0, tpu_border = 0;
	u64 pbe_raw[8][3] = { { 0 } };
	u64 pds_bgnd[3] = { 0 }, pds_pr_bgnd[3] = { 0 };
	u32 clear_reg[8] = { 0 };
	u32 px_out = 0, bgobjdepth = 0, bgobjvals = 0, isp_aa = 0, isp_ctl = 0;
	u32 ev_info = 0, view_idx = 0, ev_data = 0, zls_stride = 0, sls_stride = 0;
	bool is_pr = !!(job_flags & DRM_PVR_SUBMIT_JOB_FRAG_CMD_PARTIAL_RENDER);
	int n, ret;

	if (rt_idx >= 2U)
		return -EINVAL;

	/* Unused FRAG_PR (submitted ahead of final FRAG) is a clean no-op when TA didn't OOM */
	if (is_pr)
		return 0;

	ret = sr_init(&sr, stream, stream_len, NULL);
	if (ret)
		return ret;

	ret |= sr_u64(&sr, &scissor_base);
	ret |= sr_u64(&sr, &dbias_base);
	ret |= sr_u64(&sr, &oclqry_base);
	ret |= sr_u64(&sr, &zlsctl);
	ret |= sr_u64(&sr, &zls_base);
	ret |= sr_u64(&sr, &sls_base);
	ret |= sr_get(&sr, pbe_raw, sizeof(pbe_raw), sizeof(u64));
	ret |= sr_u64(&sr, &tpu_border);
	ret |= sr_get(&sr, pds_bgnd, sizeof(pds_bgnd), sizeof(u64));
	ret |= sr_get(&sr, pds_pr_bgnd, sizeof(pds_pr_bgnd), sizeof(u64));
	ret |= sr_get(&sr, clear_reg, sizeof(clear_reg), sizeof(u64));
	ret |= sr_u32(&sr, &px_out);
	ret |= sr_u32(&sr, &bgobjdepth);
	ret |= sr_u32(&sr, &bgobjvals);
	ret |= sr_u32(&sr, &isp_aa);
	ret |= sr_u32(&sr, &isp_ctl);
	ret |= sr_u32(&sr, &ev_info);
	ret |= sr_u32(&sr, &view_idx);
	ret |= sr_u32(&sr, &ev_data);
	ret |= sr_u32(&sr, &zls_stride);
	ret |= sr_u32(&sr, &sls_stride);
	if (ret)
		return ret;

	mutex_lock(&fdev->hw_lock);
	memset(&fdev->job->u.frag, 0, sizeof(fdev->job->u.frag));
	fdev->job->u.frag.pc_phys = page_to_phys(ctx->vm_ctx->pc_page);
	fdev->job->u.frag.is_partial_render = 0U;
	fdev->job->u.frag.isp_mtile_base =
		hwrt->rt_data[rt_idx].macrotile_array_dev_addr ?
		hwrt->rt_data[rt_idx].macrotile_array_dev_addr :
		hwrt->rt_data[rt_idx].region_header_dev_addr;
	fdev->job->u.frag.isp_mtile_size = hwrt->isp_mtile_size;
	fdev->job->u.frag.isp_rgn_stride =
		hwrt->region_header_size ? hwrt->region_header_size :
					   (4U * hwrt->mtile_stride);
	fdev->job->u.frag.isp_aa = isp_aa;
	fdev->job->u.frag.isp_ctl = isp_ctl;
	fdev->job->u.frag.isp_bgobjdepth = bgobjdepth;
	fdev->job->u.frag.isp_bgobjvals = bgobjvals;
	fdev->job->u.frag.isp_scissor_base = scissor_base;
	fdev->job->u.frag.isp_dbias_base = dbias_base;
	fdev->job->u.frag.isp_oclqry_base = oclqry_base;
	fdev->job->u.frag.isp_zlsctl = zlsctl;
	fdev->job->u.frag.isp_zload_store_base = zls_base;
	fdev->job->u.frag.isp_stencil_load_store_base = sls_base;
	fdev->job->u.frag.multi_sample_ctl = hwrt->multi_sample_ctl;
	fdev->job->u.frag.flipped_multi_sample_ctl = hwrt->flipped_multi_sample_ctl;
	fdev->job->u.frag.tpu_border_colour_table = tpu_border;
	for (n = 0; n < 3; n++)
		fdev->job->u.frag.pds_bgnd[n] = pds_bgnd[n];
	for (n = 0; n < 8; n++) {
		fdev->job->u.frag.pbe_word[n][0] = pbe_raw[n][0];
		fdev->job->u.frag.pbe_word[n][1] = pbe_raw[n][1];
		fdev->job->u.frag.usc_clear_register[n] = clear_reg[n];
	}
	fdev->job->u.frag.usc_pixel_output_ctrl = px_out;
	fdev->job->u.frag.view_idx = view_idx;
	fdev->job->u.frag.event_pixel_pds_code = 0x80U;
	fdev->job->u.frag.event_pixel_pds_data = ev_data;
	fdev->job->u.frag.event_pixel_pds_info = ev_info;

	if (hwrt->rt_has_geom[rt_idx]) {
		fdev->job->u.frag.pm = hwrt->rt_pm_state[rt_idx];
	} else {
		fdev->job->u.frag.pm.local_fl_base = lfl->active_base_va;
		fdev->job->u.frag.pm.local_fl_sp = lfl->live_sp;
		fdev->job->u.frag.pm.global_fl_base = gfl->active_base_va;
		fdev->job->u.frag.pm.global_fl_sp = gfl->live_sp;
		fdev->job->u.frag.pm.mtile_array_addr = hwrt->rt_data[rt_idx].macrotile_array_dev_addr;
		fdev->job->u.frag.pm.vheap_table_addr = hwrt->vheap_table_dev_addr;
		fdev->job->u.frag.pm.mlist_addr = hwrt->rt_data[rt_idx].pm_mlist_dev_addr;
		fdev->job->u.frag.pm.shared_pb = (lfl == gfl) ? 1U : 0U;
	}
	wmb();

	ret = fugu_send_cmd_locked(fdev, OPEN_ROGUE_CMD_FRAG_EXEC, 0ULL, 0U, 0U);
	if (!ret) {
		/* Save post-render freed freelist SPs back */
		lfl->live_sp = fdev->job->pm_out.local_fl_sp;
		lfl->pb_pages = fdev->job->pm_out.local_fl_pb_pages;
		lfl->mmu_pages = fdev->job->pm_out.local_fl_mmu_pages;
		gfl->live_sp = fdev->job->pm_out.global_fl_sp;
		gfl->pb_pages = fdev->job->pm_out.global_fl_pb_pages;
		gfl->mmu_pages = fdev->job->pm_out.global_fl_mmu_pages;
		hwrt->rt_has_geom[rt_idx] = false;
	}
	mutex_unlock(&fdev->hw_lock);
	return ret;
}

/*
 * IOCTL 0x0D: DRM_IOCTL_PVR_SUBMIT_JOBS
 */
int fugu_pvr_ioctl_submit_jobs(struct drm_device *dev, void *data, struct drm_file *file)
{
	struct fugu_rgx_device *fdev = to_fugu_dev(dev);
	struct fugu_pvr_file *pf = file->driver_priv;
	struct drm_pvr_ioctl_submit_jobs_args *args = data;
	u32 i, stride;
	int ret = 0;

	if (!args->jobs.count)
		return 0;
	if (args->jobs.count > 64U || !args->jobs.array)
		return -EINVAL;

	stride = args->jobs.stride ? args->jobs.stride : sizeof(struct drm_pvr_job);

	for (i = 0; i < args->jobs.count; i++) {
		struct drm_pvr_job job = { 0 };
		struct fugu_pvr_ctx *ctx = NULL;
		struct fugu_pvr_hwrt_dataset *hwrt = NULL;
		u8 *kstream = NULL;

		if (copy_from_user(&job,
				   u64_to_user_ptr(args->jobs.array + (u64)i * stride),
				   min_t(u32, stride, sizeof(job))))
			return -EFAULT;

		/* 1. Wait on input sync_ops */
		ret = fugu_pvr_process_sync_ops(file, &job.sync_ops, false);
		if (ret)
			return ret;

		/* 2. Null job (context_handle == 0, no cmd_stream) -> sync only */
		if (job.context_handle == 0U && job.cmd_stream_len == 0U) {
			ret = fugu_pvr_process_sync_ops(file, &job.sync_ops, true);
			if (ret)
				return ret;
			continue;
		}

		ctx = fugu_pvr_ctx_lookup(pf, job.context_handle);
		if (!ctx)
			return -EINVAL;

		if (!job.cmd_stream || !job.cmd_stream_len || job.cmd_stream_len > 8192U) {
			fugu_pvr_ctx_put(ctx);
			return -EINVAL;
		}

		kstream = memdup_user(u64_to_user_ptr(job.cmd_stream), job.cmd_stream_len);
		if (IS_ERR(kstream)) {
			fugu_pvr_ctx_put(ctx);
			return PTR_ERR(kstream);
		}

		/* Ensure all CPU writes in WB-mapped shmem BOs hit DRAM before GPU reads */
		fugu_pvr_flush_cpu_mapped_bos(ctx->vm_ctx);

		switch (job.type) {
		case DRM_PVR_JOB_TYPE_COMPUTE:
			ret = fugu_pvr_exec_compute(fdev, ctx, kstream, job.cmd_stream_len);
			if (!ret)
				fugu_pvr_flush_cpu_mapped_bos(ctx->vm_ctx);
			break;

		case DRM_PVR_JOB_TYPE_TRANSFER_FRAG:
			ret = fugu_pvr_exec_transfer(fdev, ctx, kstream, job.cmd_stream_len);
			if (!ret)
				fugu_pvr_flush_cpu_mapped_bos(ctx->vm_ctx);
			break;

		case DRM_PVR_JOB_TYPE_GEOMETRY:
			hwrt = fugu_pvr_hwrt_lookup(pf, job.hwrt.set_handle);
			if (!hwrt) {
				ret = -EINVAL;
			} else {
				ret = fugu_pvr_exec_geometry(fdev, ctx, hwrt,
							     job.hwrt.data_index,
							     job.flags, kstream,
							     job.cmd_stream_len);
				fugu_pvr_hwrt_put(hwrt);
			}
			break;

		case DRM_PVR_JOB_TYPE_FRAGMENT:
			hwrt = fugu_pvr_hwrt_lookup(pf, job.hwrt.set_handle);
			if (!hwrt) {
				ret = -EINVAL;
			} else {
				ret = fugu_pvr_exec_fragment(fdev, ctx, hwrt,
							     job.hwrt.data_index,
							     job.flags, kstream,
							     job.cmd_stream_len);
				if (!ret)
					fugu_pvr_flush_cpu_mapped_bos(ctx->vm_ctx);
				fugu_pvr_hwrt_put(hwrt);
			}
			break;

		default:
			ret = -EINVAL;
			break;
		}

		kfree(kstream);
		fugu_pvr_ctx_put(ctx);
		if (ret) {
			/*
			 * Signal output syncobjs for the failed job and any
			 * queued follow-on jobs in this batch so clients never
			 * deadlock waiting on an unsignaled timeline/binary fence.
			 */
			u32 j;

			(void)fugu_pvr_process_sync_ops(file, &job.sync_ops, true);
			for (j = i + 1U; j < args->jobs.count; j++) {
				struct drm_pvr_job rem = { 0 };

				if (copy_from_user(&rem,
						   u64_to_user_ptr(args->jobs.array +
								   (u64)j * stride),
						   min_t(u32, stride, sizeof(rem))) == 0)
					(void)fugu_pvr_process_sync_ops(file, &rem.sync_ops, true);
			}
			return ret;
		}

		/* 3. Signal output sync_ops */
		ret = fugu_pvr_process_sync_ops(file, &job.sync_ops, true);
		if (ret)
			return ret;
	}

	return 0;
}
