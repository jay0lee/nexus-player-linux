# SPDX-License-Identifier: GPL-2.0-only OR MIT
# Target profile template: PowerVR GX6250 (MediaTek MT8173 / MT8176)
# Devices: Acer Chromebook R13 (elm/hana), Amazon Fire TV 2 (sloane)

BVNC_B := 4
BVNC_V := 40
BVNC_N := 2
BVNC_C := 51
BVNC_STR := $(BVNC_B).$(BVNC_V).$(BVNC_N).$(BVNC_C)

META_CORE_VER := 0x19
META_COREMEM_SIZE := 32768
RGX_NUM_CLUSTERS := 2
RGX_SLC_SIZE_KB := 128
RGX_HAS_TLA := 1
RGX_HAS_COMPUTE := 1
