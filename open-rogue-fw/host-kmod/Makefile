# SPDX-License-Identifier: GPL-2.0-only OR MIT
KDIR ?= /lib/modules/$(shell uname -r)/build
EXTRA_SYMS := $(wildcard $(KDIR)/sound/Module.symvers) $(wildcard $(KDIR)/drivers/media/cec/Module.symvers)

obj-m += fugu_rgx_drm.o fugu_led.o fugu_it8566_cec.o
fugu_rgx_drm-y := moorefield_pwr.o fugu_rgx_kms.o fugu_hdmi_audio.o fugu_rgx_pvr.o fugu_rgx_drm_main.o

ccflags-y += -fno-stack-protector -I$(src)/../firmware/include -I$(src)/../include/uapi

all:
	ln -sfn fugu_rgx_drm.c $(CURDIR)/fugu_rgx_drm_main.c
	$(MAKE) -C $(KDIR) M=$(CURDIR) KBUILD_EXTRA_SYMBOLS="$(EXTRA_SYMS)" modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -f $(CURDIR)/fugu_rgx_drm_main.c
