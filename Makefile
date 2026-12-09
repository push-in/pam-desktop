# PAM Desktop: the native host, in C11 (no Rust). The PHP packages live in
# packages/; this builds the `pam-desktop` executable the Composer launcher
# downloads (packages/desktop/bin/pam-desktop) and runs every C test.
#
#   make                  build/pam-desktop: release flags (-O3, LTO, stripped)
#   make DEBUG=1          build-debug/pam-desktop (-O1 -g, no LTO, symbols kept)
#   make windows          build/pam-desktop.exe (mingw-w64 cross build, same flags)
#   make test             unit tests of the core, host, ssh module and pixels
#   make asan             the same under ASan + UBSan + LSan
#   make corpus           the C trace driver on the trace corpus (CORPUS=dir)
#   make package VERSION=x.y.z TARGET=x86_64-unknown-linux-gnu
#                         the release archive (scripts/package-host.sh)
#   make check-engine     engine/ still matches engine/UPSTREAM
#
# Linux uses the GTK 4 backend (backends/gtk); macOS builds AppKit
# (backends/appkit, BACKEND=appkit) and Windows Win32 with mingw-w64
# (backends/win32). PKG_CONFIG_PATH may point at a sysroot with the GTK 4
# development packages. JOBS sets the parallelism of every sub-make.

JOBS ?= 4
DEBUG ?=
UNAME := $(shell uname -s)
CC ?= cc
IS_CLANG := $(shell $(CC) --version 2>/dev/null | grep -qi clang && echo 1)

ifeq ($(DEBUG),1)
BUILD ?= build-debug
OPTFLAGS = -O1 -g
LTOFLAGS =
STRIP_FLAG =
INSTALL_HOST = cp $(1) $(2)
else
# The release profile. The Rust host shipped with opt-level 3, fat LTO and
# stripped symbols; the C host ships with at least as much. The parity corpus
# is byte-identical with these flags (never add -ffast-math or FP contraction).
BUILD ?= build
OPTFLAGS = -O3
LTOFLAGS = $(if $(IS_CLANG),-flto=thin,-flto=auto -ffat-lto-objects)
# Linux: linked with its symbols (build/host/pam-desktop, for profiling),
# stripped into build/pam-desktop.
STRIP_FLAG = $(if $(filter Darwin,$(UNAME)),-Wl$(,)-dead_strip,)
INSTALL_HOST = $(if $(filter Darwin,$(UNAME)),cp $(1) $(2),strip --strip-all -o $(2) $(1))
endif
, := ,

ifeq ($(UNAME),Darwin)
BACKEND ?= appkit
# Every object for the oldest supported macOS, like the AppKit backend.
export MACOSX_DEPLOYMENT_TARGET ?= 12.0
else
BACKEND ?= gtk
endif

ABS_BUILD = $(abspath $(BUILD))
RELEASE_FLAG = $(if $(filter 1,$(DEBUG)),,RELEASE=1)
SUBMAKE = $(MAKE) -j$(JOBS)

all: $(BUILD)/pam-desktop

$(BUILD)/pam-desktop: FORCE
	@mkdir -p $(BUILD)
	$(SUBMAKE) -C host BUILD=$(ABS_BUILD)/host BACKEND=$(BACKEND) \
		OPT="$(OPTFLAGS) $(LTOFLAGS)" LDFLAGS="$(OPTFLAGS) $(LTOFLAGS) $(STRIP_FLAG)" \
		CORE_MAKEFLAGS='CFLAGS="$(OPTFLAGS) $(LTOFLAGS)" ENGINE_OPT="$(OPTFLAGS) $(LTOFLAGS)"' \
		BACKEND_MAKEFLAGS="$(RELEASE_FLAG)" app
	$(call INSTALL_HOST,$(ABS_BUILD)/host/pam-desktop,$@)

# pam-desktop.exe for Windows x86_64, cross-built with mingw-w64 (Linux, or
# MSYS2's MINGW64 shell with WINDOWS_PREFIX=). Same release flags; GCC's
# LTO needs the gcc-ar wrapper for the archives. arm64: llvm-mingw,
# WINDOWS_PREFIX=aarch64-w64-mingw32- WINDOWS_COMPILER=clang (thin LTO).
WINDOWS_PREFIX ?= x86_64-w64-mingw32-
WINDOWS_COMPILER ?= gcc
WINDOWS_LTO = $(if $(filter clang,$(WINDOWS_COMPILER)),-flto=thin,-flto=auto -ffat-lto-objects)
WINDOWS_AR = $(WINDOWS_PREFIX)$(if $(filter clang,$(WINDOWS_COMPILER)),llvm-ar,gcc-ar)
WINDOWS_OPTFLAGS = $(if $(filter 1,$(DEBUG)),-O1 -g,-O3 $(WINDOWS_LTO))
windows:
	@mkdir -p $(BUILD)
	$(SUBMAKE) -C host WINDOWS_BUILD=$(ABS_BUILD)/windows WINDOWS_CC=$(WINDOWS_PREFIX)$(WINDOWS_COMPILER) \
		WINDOWS_AR=$(WINDOWS_AR) WINDOWS_OPT="$(WINDOWS_OPTFLAGS)" \
		WINDOWS_LDFLAGS="-mwindows $(WINDOWS_OPTFLAGS) $(if $(filter 1,$(DEBUG)),,-s)" windows-app
	cp $(ABS_BUILD)/windows/pam-desktop.exe $(BUILD)/pam-desktop.exe

test:
	scripts/check-domains.sh
	$(SUBMAKE) -C core BUILD=$(ABS_BUILD)/test/core test
	$(SUBMAKE) -C host BUILD=$(ABS_BUILD)/test/host test
	$(SUBMAKE) -C host BUILD=$(ABS_BUILD)/test/host core-test
	$(SUBMAKE) -C host BUILD=$(ABS_BUILD)/test/host ssh-test
	$(SUBMAKE) -C host/modules/ssh BUILD=$(ABS_BUILD)/test/ssh test
	$(SUBMAKE) -C pixels BUILD=$(ABS_BUILD)/test/pixels test

asan:
	$(SUBMAKE) -C core BUILD=$(ABS_BUILD)/asan/core asan
	$(SUBMAKE) -C host BUILD=$(ABS_BUILD)/asan/host asan
	$(SUBMAKE) -C host BUILD=$(ABS_BUILD)/asan/host ssh-asan
	$(SUBMAKE) -C host/modules/ssh BUILD=$(ABS_BUILD)/asan/ssh SAN=1 test

# The C trace driver over a corpus of .pdt traces and their Rust references
# (scripts/trace/corpus.sh; see docs/trace-format.md).
CORPUS ?=
corpus:
	$(SUBMAKE) -C core BUILD=$(ABS_BUILD)/corpus CFLAGS="$(OPTFLAGS) $(LTOFLAGS)" all
	DRIVER=$(ABS_BUILD)/corpus/trace_driver scripts/trace/corpus.sh $(CORPUS)

VERSION ?=
TARGET ?=
package: $(BUILD)/pam-desktop
	@test -n "$(VERSION)" && test -n "$(TARGET)" || { echo "make package VERSION=x.y.z TARGET=<triple>"; exit 2; }
	scripts/package-host.sh $(BUILD)/pam-desktop $(BUILD)/dist $(VERSION) $(TARGET)

check-engine:
	scripts/check-engine.sh

clean:
	rm -rf build build-debug

FORCE:
.PHONY: all windows test asan corpus package check-engine clean FORCE
