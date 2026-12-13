# SPDX-License-Identifier: GPL-2.0-only OR MIT
CC              ?= gcc
# Target baseline x86-64 tuned for Intel Atom Z3560 (Silvermont, x86-64-v2; no AVX/BMI)
ISA_CFLAGS      ?= -march=x86-64 -mtune=silvermont -mno-avx -mno-avx2 -mno-bmi -mno-bmi2
CFLAGS          ?= -O2 $(ISA_CFLAGS) -Wall -Wextra -Werror
CPPFLAGS        += -I../include/uapi -I/usr/include/libdrm -I.
WAYLAND_SCANNER ?= wayland-scanner
WL_PROTOS       ?= /usr/share/wayland-protocols

TARGETS := fugu_2d_bench fugu_kms_test fugu_x11_demo
ifneq ($(wildcard $(WL_PROTOS)/stable/xdg-shell/xdg-shell.xml),)
TARGETS += fugu_wayland_demo
endif

all: $(TARGETS)

fugu_2d_bench: fugu_2d_bench.c ../include/uapi/fugu_rgx_drm.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ fugu_2d_bench.c

fugu_kms_test: fugu_kms_test.c ../include/uapi/fugu_rgx_drm.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ fugu_kms_test.c -ldrm -lm

fugu_x11_demo: fugu_x11_demo.c ../include/uapi/fugu_rgx_drm.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ fugu_x11_demo.c -lX11 -lm

xdg-shell-client-protocol.h: $(WL_PROTOS)/stable/xdg-shell/xdg-shell.xml
	$(WAYLAND_SCANNER) client-header $< $@

xdg-shell-protocol.c: $(WL_PROTOS)/stable/xdg-shell/xdg-shell.xml
	$(WAYLAND_SCANNER) private-code $< $@

xdg-decoration-unstable-v1-client-protocol.h: $(WL_PROTOS)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
	$(WAYLAND_SCANNER) client-header $< $@

xdg-decoration-unstable-v1-protocol.c: $(WL_PROTOS)/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml
	$(WAYLAND_SCANNER) private-code $< $@

fugu_wayland_demo: fugu_wayland_demo.c xdg-shell-client-protocol.h xdg-shell-protocol.c xdg-decoration-unstable-v1-client-protocol.h xdg-decoration-unstable-v1-protocol.c ../include/uapi/fugu_rgx_drm.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ fugu_wayland_demo.c xdg-shell-protocol.c xdg-decoration-unstable-v1-protocol.c -lwayland-client -ldrm -lm

clean:
	rm -f fugu_2d_bench fugu_kms_test fugu_x11_demo fugu_wayland_demo \
	      xdg-shell-client-protocol.h xdg-shell-protocol.c \
	      xdg-decoration-unstable-v1-client-protocol.h xdg-decoration-unstable-v1-protocol.c
