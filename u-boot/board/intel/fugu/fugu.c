// SPDX-License-Identifier: GPL-2.0+
/*
 * Board support for ASUS/Google Nexus Player (fugu - Intel Atom Z3560)
 */
#include <env.h>
#include <init.h>
#include <vesa.h>
#include <linux/string.h>
#include <acpi/acpi_table.h>
#include <asm/pmu.h>
#include <asm/u-boot-x86.h>

/* List of Intel Tangier/Anniedale LSSs */
#define PMU_LSS_TANGIER_SDIO0_01	1

/* IFWI/droidboot places AOSP boot_img_hdr at 0x10007800 before jumping to 0x10f00000 */
#define FUGU_AOSP_HDR_ADDR		0x10007800UL
#define FUGU_DEFAULT_KADDR		0x10008000UL
#define FUGU_DEFAULT_RADDR		0x11000000UL
#define FUGU_FB_BASE			0x3f700000UL
#define FUGU_FB_WIDTH			1920
#define FUGU_FB_HEIGHT			1080
#define FUGU_FB_STRIDE			7680
#define BZIMAGE_HDRS_MAGIC		0x53726448U /* "HdrS" */
#define FUGU_BOOTGUARD_ADDR		0x0fffff00UL
#define FUGU_BOOTGUARD_MAGIC		0x4655475554525931ULL /* "FUGUTRY1" */

struct fugu_aosp_hdr {
	char magic[8];
	u32 kernel_size;
	u32 kernel_addr;
	u32 ramdisk_size;
	u32 ramdisk_addr;
	u32 second_size;
	u32 second_addr;
	u32 tags_addr;
	u32 page_size;
	u32 unused[2];
	char name[16];
	char cmdline[512];
} __packed;

int board_early_init_r(void)
{
	struct vesa_mode_info *vesa = &mode_info.vesa;

	pmu_turn_power(PMU_LSS_TANGIER_SDIO0_01, true);

	/*
	 * Populate VESA/EFI linear framebuffer parameters from droidboot's
	 * active 1920x1080x32 HDMI Pipe B scanout buffer @ 0x3f700000 so
	 * zboot hands it cleanly to Linux earlycon=efifb and simpledrm.
	 */
	vesa->x_resolution = FUGU_FB_WIDTH;
	vesa->y_resolution = FUGU_FB_HEIGHT;
	vesa->bits_per_pixel = 32;
	vesa->bytes_per_scanline = FUGU_FB_STRIDE;
	vesa->phys_base_ptr = FUGU_FB_BASE;
	vesa->red_mask_size = 8;
	vesa->red_mask_pos = 16;
	vesa->green_mask_size = 8;
	vesa->green_mask_pos = 8;
	vesa->blue_mask_size = 8;
	vesa->blue_mask_pos = 0;
	vesa->reserved_mask_size = 8;
	vesa->reserved_mask_pos = 24;

	return 0;
}

int board_late_init(void)
{
	const struct fugu_aosp_hdr *hdr =
		(const struct fugu_aosp_hdr *)FUGU_AOSP_HDR_ADDR;

	printf("\n========================================================\n");
	printf(" [FUGU] U-Boot SFI -> ACPI Bridge (Intel Atom Z3560 x64)\n");
	printf(" [FUGU] HDMI 1080p LFB @ 0x%08lx\n", FUGU_FB_BASE);
	printf("========================================================\n");

	if (!memcmp(hdr->magic, "ANDROID!", 8) &&
	    hdr->kernel_size > 1024 &&
	    hdr->kernel_addr >= 0x00100000 &&
	    hdr->kernel_addr < 0x3f000000) {
		const u32 *hdrs = (const u32 *)((ulong)hdr->kernel_addr + 0x202);

		printf(" [FUGU] AOSP header found @ 0x%08lx (k=0x%x@0x%x r=0x%x@0x%x)\n",
		       FUGU_AOSP_HDR_ADDR, hdr->kernel_size, hdr->kernel_addr,
		       hdr->ramdisk_size, hdr->ramdisk_addr);

		if (*hdrs == BZIMAGE_HDRS_MAGIC) {
			if (strstr(hdr->cmdline, "fugu_bootmode=emmc")) {
				volatile u64 *guard = (volatile u64 *)FUGU_BOOTGUARD_ADDR;

				if (*guard == FUGU_BOOTGUARD_MAGIC) {
					*guard = 0;
					asm volatile("clflush (%0)" :: "r"(guard) : "memory");
					printf(" [FUGU] BOOTGUARD: Previous eMMC boot failed; booting safe fallback kernel!\n");
				} else {
					*guard = FUGU_BOOTGUARD_MAGIC;
					asm volatile("clflush (%0)" :: "r"(guard) : "memory");
					printf(" [FUGU] Cold-boot eMMC mode (mmc 0:b primary, RAM fallback)\n");
					env_set("boot_emmc_first", "1");
				}
			}
			env_set_hex("ram_kaddr", hdr->kernel_addr);
			env_set_hex("ram_ksize", hdr->kernel_size);
			env_set_hex("ram_raddr", hdr->ramdisk_size ? hdr->ramdisk_addr : 0);
			env_set_hex("ram_rsize", hdr->ramdisk_size);
			return 0;
		}
	}

	/* Direct fallback: inspect default kernel load address 0x10008000 for "HdrS" */
	if (*(const u32 *)(FUGU_DEFAULT_KADDR + 0x202) == BZIMAGE_HDRS_MAGIC) {
		u8 setup_sects = *(const u8 *)(FUGU_DEFAULT_KADDR + 0x1f1);
		u32 syssize = *(const u32 *)(FUGU_DEFAULT_KADDR + 0x1f4);
		u32 ksize = ((u32)(setup_sects ? setup_sects : 4) + 1) * 512 + syssize * 16;
		const u8 *rd = (const u8 *)FUGU_DEFAULT_RADDR;

		printf(" [FUGU] Direct bzImage HdrS found @ 0x%08lx (calc size=0x%x)\n",
		       FUGU_DEFAULT_KADDR, ksize);
		env_set("boot_emmc_first", "1");
		env_set_hex("ram_kaddr", FUGU_DEFAULT_KADDR);
		env_set_hex("ram_ksize", ksize);
		if (rd[0] == 0x1f && rd[1] == 0x8b) {
			printf(" [FUGU] Direct gzip initrd found @ 0x%08lx\n",
			       FUGU_DEFAULT_RADDR);
			env_set_hex("ram_raddr", FUGU_DEFAULT_RADDR);
			env_set_hex("ram_rsize", 0x00400000); /* 4 MiB max gzip stream */
		} else {
			env_set_hex("ram_raddr", 0);
			env_set_hex("ram_rsize", 0);
		}
	} else {
		printf(" [FUGU] No RAM bzImage @ 0x10008000 (hdr magic=%02x %02x %02x %02x)\n",
		       (u8)hdr->magic[0], (u8)hdr->magic[1],
		       (u8)hdr->magic[2], (u8)hdr->magic[3]);
	}

	return 0;
}

void board_final_cleanup(void)
{
	printf(" [FUGU] Generated ACPI tables: RSDP @ 0x%08lx\n",
	       acpi_get_rsdp_addr());
}
