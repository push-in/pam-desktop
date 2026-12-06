# AppKit backend of PAM Desktop in C/Objective-C (stage 8 of
# docs/rustless-plan.md), built with Apple clang on macOS 12 or later.
#
#   make            backend library, unit tests and the trace replay tool
#                   (universal arm64 + x86_64)
#   make test       unit tests
#   make SAN=1      the same with AddressSanitizer + UBSan (build-san/, host
#                   architecture only: the sanitizer runtimes are not fat)
#   make check      the portable C files through the compiler only
#   make RELEASE=1  with thin LTO (the host's release build)
#
# PIXELS points at the C pam-desktop-pixels of stage 2 (include/ and src/).
PIXELS ?= ../../pixels
CC ?= clang
LIBTOOL ?= libtool

ifeq ($(SAN),1)
OUT ?= build-san
ARCHS ?= -arch $(shell uname -m)
SANFLAGS = -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer
OPT ?= -O1 -g
else
OUT ?= build
ARCHS ?= -arch arm64 -arch x86_64
SANFLAGS =
OPT ?= -O3 -g
endif

# RELEASE=1 (the host's release build, see the top-level Makefile): thin LTO
# like the core and the engine, so the final link optimizes across them.
ifeq ($(RELEASE),1)
OPT += -flto=thin
endif

# -ffp-contract=off: no FMA contraction, every float operation rounds like
# the Rust backend (arm64 would otherwise fuse a*b+c).
COMMON = $(ARCHS) $(OPT) $(SANFLAGS) -mmacosx-version-min=12.0 -ffp-contract=off -fno-fast-math \
	-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-sign-compare \
	-I../../include -Iinclude -I$(PIXELS)/include
CFLAGS_ALL = -std=gnu11 $(COMMON) $(CFLAGS)
OBJCFLAGS_ALL = -fobjc-arc -fmodules -Wno-nullability-completeness $(COMMON) $(OBJCFLAGS)
FRAMEWORKS = -framework AppKit -framework QuartzCore -framework CoreText -framework CoreImage \
	-framework Metal -framework AVFoundation -framework AVKit -framework CoreMedia -framework WebKit \
	-framework UserNotifications -framework UniformTypeIdentifiers -framework ImageIO
LDFLAGS_ALL = $(ARCHS) $(SANFLAGS) -mmacosx-version-min=12.0 $(FRAMEWORKS) $(LDFLAGS)

OBJC_SRC = $(wildcard src/*.m)
C_SRC = src/values.c shim/core_shim.c $(PIXELS)/src/pixels.c
OBJ = $(patsubst src/%.m,$(OUT)/src/%.o,$(OBJC_SRC)) $(OUT)/src/values.o $(OUT)/shim/core_shim.o $(OUT)/pixels/pixels.o
HEADERS = $(wildcard src/*.h) include/backend_assumed.h include/pam_desktop_appkit.h ../../include/pam_desktop_backend.h

REPLAY_CORE = $(OUT)/replay/pdt.o $(OUT)/replay/core_events.o

all: $(OUT)/libpam_desktop_appkit.a $(OUT)/appkit_tests $(OUT)/trace_replay $(OUT)/libnoscreen.dylib

$(OUT)/src/%.o: src/%.m $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(OBJCFLAGS_ALL) -c $< -o $@

$(OUT)/src/values.o: src/values.c src/values.h ../../include/pam_desktop_backend.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ALL) -c $< -o $@

$(OUT)/shim/core_shim.o: shim/core_shim.c include/backend_assumed.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ALL) -c $< -o $@

$(OUT)/pixels/pixels.o: $(PIXELS)/src/pixels.c $(PIXELS)/include/pam_desktop_pixels.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ALL) -c $< -o $@

$(OUT)/replay/%.o: replay/%.c replay/pdt.h replay/replay.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ALL) -Ireplay -c $< -o $@

# Proof helper for Macs without a display (replay/noscreen.m).
$(OUT)/libnoscreen.dylib: replay/noscreen.m
	@mkdir -p $(dir $@)
	$(CC) -dynamiclib $(OBJCFLAGS_ALL) $< -o $@ $(ARCHS) -mmacosx-version-min=12.0 -framework AppKit

$(OUT)/libpam_desktop_appkit.a: $(OBJ)
	rm -f $@
	$(LIBTOOL) -static -o $@ $^  # ar cannot write a universal archive

# The library the pam-desktop executable links (host/Makefile, BACKEND=appkit):
# the backend without core_shim.c and pixels.c, which the real core
# provides, and with pam_desktop_font_families over the shared engine. The
# executable is built per architecture (ARCHS="-arch arm64" or x86_64).
ENGINE_INCLUDE ?= ../../engine/include
APP_OBJ = $(patsubst src/%.m,$(OUT)/src/%.o,$(OBJC_SRC)) $(OUT)/src/values.o $(OUT)/shim/engine_families.o

$(OUT)/shim/engine_families.o: shim/engine_families.c include/backend_assumed.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ALL) -I$(ENGINE_INCLUDE) -c $< -o $@

$(OUT)/libpam_desktop_appkit_app.a: $(APP_OBJ)
	rm -f $@
	$(LIBTOOL) -static -o $@ $^

$(OUT)/appkit_tests: tests/appkit_tests.m $(REPLAY_CORE) $(OUT)/libpam_desktop_appkit.a
	$(CC) $(OBJCFLAGS_ALL) -Ireplay $^ -o $@ $(LDFLAGS_ALL)

$(OUT)/trace_replay: replay/main.m $(OUT)/replay/apply.o $(REPLAY_CORE) $(OUT)/libpam_desktop_appkit.a
	$(CC) $(OBJCFLAGS_ALL) -Ireplay $^ -o $@ $(LDFLAGS_ALL)

test: $(OUT)/appkit_tests
	$(OUT)/appkit_tests

# Any host: the portable C compiles (gcc or clang, no AppKit needed).
check:
	$(CC) -std=gnu11 -fsyntax-only -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
		-I../../include -Iinclude -I$(PIXELS)/include src/values.c shim/core_shim.c
	$(CC) -std=gnu11 -fsyntax-only -Wall -Wno-unused-parameter -Wno-sign-compare -I../../include -Ireplay \
		replay/pdt.c replay/apply.c replay/core_events.c

clean:
	rm -rf build build-san

.PHONY: all test check clean
