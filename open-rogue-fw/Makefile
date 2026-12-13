# SPDX-License-Identifier: GPL-2.0-only OR MIT
#
# open-rogue-fw: Clean-room Open-Source PowerVR Rogue META2 Firmware
#

PROFILE       ?= 1_72_4_12
CONFIG_MK     := configs/bvnc_$(PROFILE).mk
ifeq ($(wildcard $(CONFIG_MK)),)
$(error Unknown BVNC profile '$(PROFILE)' - missing $(CONFIG_MK))
endif
include $(CONFIG_MK)

CROSS_COMPILE ?= $(HOME)/opt/metag-elf/bin/metag-elf-
CC            := $(CROSS_COMPILE)gcc
OBJDUMP       := $(CROSS_COMPILE)objdump
PYTHON3       ?= python3

BUILD_DIR     := build/$(PROFILE)
ELF_OUT       := $(BUILD_DIR)/open-rogue-fw.elf
DIS_OUT       := $(BUILD_DIR)/open-rogue-fw.dis
LDR_OUT       := $(BUILD_DIR)/open-rogue-fw.ldr
DRM_FW_OUT    := $(BUILD_DIR)/rogue_$(BVNC_STR)_v1.fw
BLOB_HDR_OUT  := $(BUILD_DIR)/open_rogue_fw_ldr_blob.h

CFLAGS := -O2 -Wall -Wextra -Werror \
          -ffreestanding -nostdlib -fno-builtin \
          -mmetac=2.1 -mno-minim \
          -Ifirmware/include -Ifirmware/arch/metag \
          -DBVNC_B=$(BVNC_B) -DBVNC_V=$(BVNC_V) \
          -DBVNC_N=$(BVNC_N) -DBVNC_C=$(BVNC_C) \
          -DBVNC_STR=\"$(BVNC_STR)\" \
          -DRGX_HAS_TLA=$(RGX_HAS_TLA) \
          -DRGX_HAS_COMPUTE=$(RGX_HAS_COMPUTE)

ASFLAGS := -mmetac=2.1 -mno-minim -Ifirmware/include -Ifirmware/arch/metag
LDFLAGS := -nostdlib -Wl,-T,firmware/arch/metag/linker.ld -Wl,--gc-sections

OBJS := $(BUILD_DIR)/bootldr.o \
        $(BUILD_DIR)/start.o \
        $(BUILD_DIR)/main.o \
        $(BUILD_DIR)/tla_2d.o \
        $(BUILD_DIR)/gpu_3d.o

.PHONY: all clean inspect

all: $(LDR_OUT) $(DRM_FW_OUT) $(DIS_OUT) $(BLOB_HDR_OUT)

$(BUILD_DIR)/%.o: firmware/arch/metag/%.S $(CONFIG_MK)
	@mkdir -p $(BUILD_DIR)
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: firmware/src/%.c firmware/include/rogue_cr.h firmware/include/open_rogue_fwif.h firmware/include/rogue_tla_csb.h $(CONFIG_MK)
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(ELF_OUT): $(OBJS) firmware/arch/metag/linker.ld
	$(CC) $(CFLAGS) $(LDFLAGS) $(OBJS) -lgcc -o $@

$(DIS_OUT): $(ELF_OUT)
	$(OBJDUMP) -d -h -t $< > $@

$(LDR_OUT) $(DRM_FW_OUT): $(ELF_OUT) scripts/meta_ldr.py
	$(PYTHON3) scripts/meta_ldr.py pack \
		--elf $(ELF_OUT) \
		-o $(LDR_OUT) \
		--sp 0x3888c000 \
		--bvnc $(BVNC_STR) \
		--drm-fw $(DRM_FW_OUT)

$(BLOB_HDR_OUT): $(LDR_OUT)
	$(PYTHON3) -c 'data = open("$(LDR_OUT)", "rb").read(); \
		hex_bytes = ", ".join(f"0x{b:02x}" for b in data); \
		open("$@", "w").write(f"/* Auto-generated from $(LDR_OUT) ({len(data)} bytes) */\nstatic const unsigned char open_rogue_fw_ldr_blob[] = {{ {hex_bytes} }};\n")'

inspect: $(LDR_OUT)
	$(PYTHON3) scripts/meta_ldr.py inspect $(DRM_FW_OUT)

clean:
	rm -rf build
