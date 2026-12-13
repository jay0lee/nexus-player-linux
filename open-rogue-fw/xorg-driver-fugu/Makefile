# SPDX-License-Identifier: GPL-2.0-only OR MIT
CC          ?= gcc
PKG_CONFIG  ?= pkg-config
XORG_CFLAGS := $(shell $(PKG_CONFIG) --cflags xorg-server libdrm)
DRM_LIBS    := $(shell $(PKG_CONFIG) --libs libdrm)
MODULEDIR   := $(shell $(PKG_CONFIG) --variable=moduledir xorg-server)/drivers

# Target baseline x86-64 tuned for Intel Atom Z3560 (Silvermont, x86-64-v2; no AVX/BMI)
ISA_CFLAGS  ?= -march=x86-64 -mtune=silvermont -mno-avx -mno-avx2 -mno-bmi -mno-bmi2
CFLAGS      ?= -O2 $(ISA_CFLAGS) -Wall -Wextra -Wno-unused-parameter
ALL_CFLAGS  := -fPIC $(CFLAGS) $(XORG_CFLAGS) -I../include/uapi

all: fugu_drv.so

fugu_drv.so: src/fugu_drv.c ../include/uapi/fugu_rgx_drm.h
	$(CC) $(ALL_CFLAGS) -shared -o $@ src/fugu_drv.c $(DRM_LIBS)

install: fugu_drv.so
	install -d $(DESTDIR)$(MODULEDIR)
	install -m 0644 fugu_drv.so $(DESTDIR)$(MODULEDIR)/fugu_drv.so
	install -d $(DESTDIR)/etc/X11/xorg.conf.d
	install -m 0644 20-fugu-rgx.conf $(DESTDIR)/etc/X11/xorg.conf.d/20-fugu-rgx.conf
	install -m 0644 asound-fugu.conf $(DESTDIR)/etc/asound.conf
	install -d $(DESTDIR)/usr/local/bin
	install -m 0755 fugu-gui $(DESTDIR)/usr/local/bin/fugu-gui

clean:
	rm -f fugu_drv.so
