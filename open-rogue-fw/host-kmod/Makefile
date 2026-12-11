# SPDX-License-Identifier: GPL-2.0-only OR MIT
KDIR ?= $(HOME)/work/linux-6.18.67
EXTRA_SYMS := $(wildcard $(KDIR)/sound/Module.symvers)

obj-m += fugu_rgx_probe.o
fugu_rgx_probe-y := moorefield_pwr.o fugu_rgx_probe_main.o

obj-m += fugu_rgx_fwtest.o
fugu_rgx_fwtest-y := moorefield_pwr.o fugu_rgx_fwtest_main.o

obj-m += fugu_rgx_drm.o
fugu_rgx_drm-y := moorefield_pwr.o fugu_rgx_kms.o fugu_hdmi_audio.o fugu_rgx_drm_main.o

ccflags-y += -fno-stack-protector -I$(src)/../firmware/include -I$(src)/../include/uapi

all:
	ln -sfn fugu_rgx_probe.c $(CURDIR)/fugu_rgx_probe_main.c
	ln -sfn fugu_rgx_fwtest.c $(CURDIR)/fugu_rgx_fwtest_main.c
	ln -sfn fugu_rgx_drm.c $(CURDIR)/fugu_rgx_drm_main.c
	$(MAKE) -C $(KDIR) M=$(CURDIR) KBUILD_EXTRA_SYMBOLS="$(EXTRA_SYMS)" modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -f $(CURDIR)/fugu_rgx_probe_main.c $(CURDIR)/fugu_rgx_fwtest_main.c $(CURDIR)/fugu_rgx_drm_main.c
