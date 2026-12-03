# Win32 backend of PAM Desktop in C (stage 9 of docs/rustless-plan.md).
#
# Cross-builds with mingw-w64 (x86_64-w64-mingw32-gcc; arm64 with
# llvm-mingw: make CC=aarch64-w64-mingw32-clang) and runs the tests and the
# trace replay under Wine (see tools/Dockerfile and tools/run.sh).
#
#   make            backend library, unit tests, replay tool
#   make test       unit tests under Wine
CC ?= x86_64-w64-mingw32-gcc
AR ?= x86_64-w64-mingw32-ar
ifeq ($(origin CC),default)
CC = x86_64-w64-mingw32-gcc
endif
ifeq ($(origin AR),default)
AR = x86_64-w64-mingw32-ar
endif
WINE ?= wine
OUT ?= build

CFLAGS ?= -O3 -g
override CFLAGS += -std=c11 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
	-ffp-contract=off -fno-fast-math -D_USE_MATH_DEFINES -I../../include -Iinclude
LIBS = -ld2d1 -ldwrite -ld3d11 -ldxgi -lwindowscodecs -lole32 -loleaut32 -luuid -ldwmapi \
	-lgdi32 -luser32 -lshell32 -lshlwapi -lcomctl32 -luxtheme -lcomdlg32 -limm32 -lruntimeobject -lmfplat -luiautomationcore -loleacc

SRC = $(wildcard src/*.c) shim/core_shim.c
OBJ = $(patsubst %.c,$(OUT)/%.o,$(SRC))

all: $(OUT)/libpam_desktop_win32.a $(OUT)/w32_tests.exe $(OUT)/trace_replay.exe

$(OUT)/%.o: %.c src/w32.h include/backend_assumed.h include/pam_desktop_win32.h ../../include/pam_desktop_backend.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DPAM_DESKTOP_NO_PIXELS -c $< -o $@

$(OUT)/libpam_desktop_win32.a: $(OBJ)
	$(AR) rcs $@ $^

# The library the pam-desktop executable links (host/Makefile, windows-app):
# the backend without core_shim.c, whose helpers the real core provides, and
# with pam_desktop_font_families over the shared engine.
ENGINE_INCLUDE ?= ../../engine/include
APP_OBJ = $(patsubst %.c,$(OUT)/%.o,$(wildcard src/*.c)) $(OUT)/shim/engine_families.o

$(OUT)/shim/engine_families.o: shim/engine_families.c include/backend_assumed.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(ENGINE_INCLUDE) -c $< -o $@

$(OUT)/libpam_desktop_win32_app.a: $(APP_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

REPLAY_CORE = replay/pdt.c replay/core_events.c

$(OUT)/w32_tests.exe: tests/w32_tests.c $(REPLAY_CORE) $(OUT)/libpam_desktop_win32.a
	$(CC) $(CFLAGS) -DPAM_DESKTOP_NO_PIXELS -std=gnu11 -Wno-sign-compare -Isrc -Ireplay $^ -o $@ $(LIBS)

$(OUT)/trace_replay.exe: replay/main.c replay/apply.c $(REPLAY_CORE) $(OUT)/libpam_desktop_win32.a
	$(CC) $(CFLAGS) -DPAM_DESKTOP_NO_PIXELS -std=gnu11 -Wno-sign-compare -Isrc -Ireplay $^ -o $@ $(LIBS)

test: $(OUT)/w32_tests.exe
	$(WINE) $(OUT)/w32_tests.exe

# UBSan in trap mode (mingw-w64 gcc has no sanitizer runtimes, so no ASan
# either: use llvm-mingw's -fsanitize=address on a Windows runner). Any
# undefined behaviour stops the program with an illegal instruction.
ubsan:
	$(MAKE) OUT=build-ubsan CFLAGS="-O1 -g -fsanitize=undefined -fsanitize-undefined-trap-on-error -fno-sanitize-recover=all"

clean:
	rm -rf $(OUT) build-ubsan

.PHONY: all test ubsan clean
