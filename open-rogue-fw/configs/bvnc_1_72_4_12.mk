# SPDX-License-Identifier: GPL-2.0-only OR MIT
# Target profile: PowerVR G6430 (Intel Moorefield / Atom Z3560 / Z3580)
# Devices: ASUS/Google Nexus Player (fugu), ASUS ZenFone 2 (ZE551ML/ZE550ML), Nokia N1

BVNC_B := 1
BVNC_V := 72
BVNC_N := 4
BVNC_C := 12
BVNC_STR := $(BVNC_B).$(BVNC_V).$(BVNC_N).$(BVNC_C)

META_CORE_VER := 0x19
META_COREMEM_SIZE := 0
RGX_NUM_CLUSTERS := 4
RGX_SLC_SIZE_KB := 256
RGX_HAS_TLA := 1
RGX_HAS_COMPUTE := 1
