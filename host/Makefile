# PAM Desktop host runtime (portable C11), stage 7 of docs/rustless-plan.md.
#   make            static library build/libpam_desktop_host.a and build/pam-desktop-host
#   make test       unit and module tests (build/*_test)
#   make asan       the same tests under AddressSanitizer + UBSan (build-asan/)
#   make glibc      the newest glibc symbol the host binary needs (must be <= 2.35)
#   make windows    the portable part and its tests for Windows (mingw-w64,
#                   build-windows/); run them with `make windows-test` (Wine)
BUILD ?= build
CC ?= cc
AR ?= ar
OPT ?= -O3
SANITIZE ?=
CFLAGS_BASE = -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -fPIC -Iinclude -Isrc -Ivendor/ryu -Ivendor/monocypher -Ivendor/bearssl/inc
CFLAGS_ALL = $(CFLAGS_BASE) $(OPT) $(SANITIZE) $(CFLAGS)
# BearSSL calls its implementations through vtables of a generic type, by
# design: clang's -fsanitize=function (part of `undefined` for C since clang
# 17) reports every such call, so vendored code goes without that check.
NO_FUNCTION_SANITIZER = $(if $(SANITIZE),$(shell $(CC) -fsanitize=undefined -fno-sanitize=function -Werror -x c -c /dev/null -o /dev/null 2>/dev/null && echo -fno-sanitize=function))
# Vendored code keeps its own warnings to itself.
CFLAGS_VENDOR = -std=c11 -D_DEFAULT_SOURCE -w -ffp-contract=off -fno-fast-math -fPIC -Ivendor/ryu \
	-Ivendor/monocypher -Ivendor/bearssl/inc -Ivendor/bearssl/src -Ivendor/sqlite $(OPT) $(SANITIZE) \
	$(NO_FUNCTION_SANITIZER) $(CFLAGS)
# The flags libsqlite3-sys 0.36 (`bundled`) compiles SQLite with, plus 0600
# for the files SQLite creates (databases, journals; board #193).
SQLITE_FLAGS = -DSQLITE_DEFAULT_FILE_PERMISSIONS=0600 -DSQLITE_CORE -DSQLITE_DEFAULT_FOREIGN_KEYS=1 -DSQLITE_ENABLE_API_ARMOR \
	-DSQLITE_ENABLE_COLUMN_METADATA -DSQLITE_ENABLE_DBSTAT_VTAB -DSQLITE_ENABLE_FTS3 \
	-DSQLITE_ENABLE_FTS3_PARENTHESIS -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_JSON1 \
	-DSQLITE_ENABLE_LOAD_EXTENSION=1 -DSQLITE_ENABLE_MEMORY_MANAGEMENT -DSQLITE_ENABLE_RTREE \
	-DSQLITE_ENABLE_STAT4 -DSQLITE_SOUNDEX -DSQLITE_THREADSAFE=1 -DSQLITE_USE_URI -DHAVE_USLEEP=1 \
	-DHAVE_ISNAN -D_POSIX_THREAD_SAFE_FUNCTIONS
LDLIBS = -lz -ldl -lm -lpthread
ifeq ($(shell uname -s),Darwin)
# keychain_macos.c: the Keychain of keyring's apple-native store.
LDLIBS += -framework Security -framework CoreFoundation
endif
LDFLAGS_ALL = $(SANITIZE) $(LDFLAGS)

SOURCES = $(sort $(filter-out src/main.c,$(wildcard src/*.c)))
OBJECTS = $(SOURCES:src/%.c=$(BUILD)/obj/%.o)
BEARSSL = aes_ct64 aes_ct64_enc aes_ct64_ctr ghash_ctmul64 gcm ccopy dec32le enc32le dec32be enc32be
VENDOR_OBJECTS = $(BEARSSL:%=$(BUILD)/vendor/bearssl_%.o) $(BUILD)/vendor/sqlite3.o \
	$(BUILD)/vendor/monocypher-ed25519.o $(EXTRA_VENDOR)
LIBRARY = $(BUILD)/libpam_desktop_host.a
# windows-app sets WINDOWS=1 rather than these on its command line, which
# would reach the core's and the engine's own makes.
ifeq ($(WINDOWS),1)
# (Spelled out: rule prerequisites expand before the windows section below.)
SOURCES = $(sort $(filter-out src/main.c src/dev_links.c,$(wildcard src/*.c)))
EXTRA_VENDOR = $(patsubst %,$(BUILD)/vendor/zlib_%.o,adler32 crc32 inffast inflate inftrees zutil)
override CFLAGS += $(WINDOWS_FLAGS)
# DLLs that only printing, media, screen readers, TLS or the network probe
# need are delay-loaded: Windows maps them on their first call instead of at
# every start (about 5 ms and 2 MB of working set less per launch). clang's
# lld takes -delayload; GNU ld links dlltool's delay-import libraries.
DELAY_DLLS = mfplat uiautomationcore comdlg32 iphlpapi secur32 crypt32
DELAY_LIBS = $(DELAY_DLLS:%=$(BUILD)/delay/lib%_delay.a)
ifneq ($(findstring clang,$(CC)),)
DELAY_LINK = $(DELAY_DLLS:%=-l%) $(DELAY_DLLS:%=-Wl,-delayload=%.dll)
else
DELAY_LINK = $(DELAY_LIBS)
endif
LDLIBS = $(DELAY_LINK) $(filter-out $(DELAY_DLLS:%=-l%),$(WIN32_LIBS) $(WINDOWS_LIBS)) -lm
DLLTOOL ?= $(patsubst %gcc,%dlltool,$(CC))
# The application manifest (windows/pam-desktop.manifest) as a resource.
WINDRES ?= $(patsubst %gcc,%windres,$(patsubst %clang,%windres,$(CC)))
APP_RESOURCES = $(BUILD)/pam-desktop.res.o
$(APP_RESOURCES): windows/pam-desktop.rc windows/pam-desktop.manifest
	@mkdir -p $(dir $@)
	$(WINDRES) -I windows -i $< -o $@
$(BUILD)/delay/lib%_delay.a: windows/delay/%.def
	@mkdir -p $(dir $@)
	$(DLLTOOL) -d $< -y $@ -D $*.dll
endif
TESTS = $(patsubst tests/%.c,$(BUILD)/%,$(wildcard tests/*_test.c))

all: $(LIBRARY) $(BUILD)/pam-desktop-host

$(BUILD)/obj/%.o: src/%.c $(wildcard src/*.h src/*.inc include/*.h) | $(BUILD)/obj
	$(CC) $(CFLAGS_ALL) -c $< -o $@

# Files that include vendored sources build with the vendor flags.
$(BUILD)/obj/ryu_d2d.o: src/ryu_d2d.c | $(BUILD)/obj
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@
$(BUILD)/obj/ed25519.o: src/ed25519.c src/ed25519.h | $(BUILD)/obj
	$(CC) $(CFLAGS_VENDOR) -Isrc -c $< -o $@
$(BUILD)/obj/aes_gcm.o: src/aes_gcm.c src/aes_gcm.h | $(BUILD)/obj
	$(CC) $(CFLAGS_VENDOR) -Isrc -c $< -o $@

$(BUILD)/vendor/bearssl_%.o: vendor/bearssl/src/%.c | $(BUILD)/vendor
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@
$(BUILD)/vendor/sqlite3.o: vendor/sqlite/sqlite3.c | $(BUILD)/vendor
	$(CC) $(CFLAGS_VENDOR) $(SQLITE_FLAGS) -c $< -o $@
$(BUILD)/vendor/monocypher-ed25519.o: vendor/monocypher/monocypher-ed25519.c | $(BUILD)/vendor
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@

$(LIBRARY): $(OBJECTS) $(VENDOR_OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/pam-desktop-host: src/main.c $(LIBRARY)
	$(CC) $(CFLAGS_ALL) $< $(LIBRARY) -o $@ $(LDFLAGS_ALL) $(HOST_LDFLAGS) $(LDLIBS)

$(BUILD)/%_test: tests/%_test.c tests/test.h $(LIBRARY)
	$(CC) $(CFLAGS_ALL) -Itests $< $(LIBRARY) -o $@ $(LDFLAGS_ALL) $(LDLIBS)

# The C side of the fixture recorder (rust-recorder/ is the Rust side).
$(BUILD)/recorder: tests/recorder.c $(LIBRARY)
	$(CC) $(CFLAGS_ALL) -Itests $< $(LIBRARY) -o $@ $(LDFLAGS_ALL) $(LDLIBS)

$(BUILD)/obj $(BUILD)/vendor:
	mkdir -p $@

test: $(TESTS) $(BUILD)/recorder
	@set -e; for t in $(TESTS); do echo "== $$t"; case $$t in /*) $$t;; *) ./$$t;; esac; done

asan:
	$(MAKE) BUILD=build-asan OPT="-O1 -g" SANITIZE="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined" test

glibc: $(BUILD)/pam-desktop-host
	@objdump -T $< | grep -o 'GLIBC_[0-9.]*' | sort -t. -k1,1 -k2,2n -k3,3n -u | tail -1

clean:
	rm -rf build build-asan

.PHONY: all test asan glibc clean windows windows-test

# Windows (mingw-w64, cross): the whole host but dev_links.c (Linux only,
# as in Rust), with zlib 1.3.1's inflate vendored (Windows has no zlib),
# SChannel for TLS, Winsock, the Credential Manager. tests/windows-build.sh
# runs this in a container and the tests under Wine.
WINDOWS_CC ?= x86_64-w64-mingw32-gcc
WINDOWS_AR ?= x86_64-w64-mingw32-ar
WINDOWS_SOURCES = $(sort $(filter-out src/main.c src/dev_links.c,$(wildcard src/*.c)))
WINDOWS_TESTS = json_test windows_test core_adapter_test host_test net_test
WINDOWS_FLAGS = -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0601 -DZ_SOLO -Ivendor/zlib
WINDOWS_LIBS = -lsecur32 -lcrypt32 -ladvapi32 -lshell32 -lbcrypt -lws2_32 -lpthread
ZLIB = adler32 crc32 inffast inflate inftrees zutil
ZLIB_OBJECTS = $(ZLIB:%=$(BUILD)/vendor/zlib_%.o)

$(BUILD)/vendor/zlib_%.o: vendor/zlib/%.c | $(BUILD)/vendor
	$(CC) $(CFLAGS_VENDOR) -Ivendor/zlib -c $< -o $@

windows:
	$(MAKE) BUILD=build-windows CC=$(WINDOWS_CC) AR=$(WINDOWS_AR) \
		CFLAGS="$(WINDOWS_FLAGS)" LDFLAGS="-static" LDLIBS="$(WINDOWS_LIBS)" HOST_LDFLAGS="-mwindows -s" \
		SOURCES="$(WINDOWS_SOURCES)" EXTRA_VENDOR="$(ZLIB:%=build-windows/vendor/zlib_%.o)" \
		$(WINDOWS_TESTS:%=build-windows/%) build-windows/pam-desktop-host build-windows/recorder

windows-test:
	@set -e; for t in $(WINDOWS_TESTS); do echo "== $$t.exe (wine)"; wine build-windows/$$t.exe; done


# The ssh module (stage 7b, host/modules/ssh) behind the core's
# pd_host_module, through adapters/ssh. Its sources compile with
# adapters/ssh/ssh_names.h forced in (the module's assumed API renamed, so it
# links next to the host's own WireMap and replies); its vendored libssh2 and
# mbedTLS build with its own Makefile; Monocypher is the host's (the same
# 4.0.2 files). `make ssh-test` runs one transcript through the adapter and
# through stage 7b's stand-ins and requires them to be identical.
#   make ssh-test SSH_DIR=../../pam-desktop-s7b-ssh/host/modules/ssh   (before the merge)
SSH_DIR ?= modules/ssh
SSH_BUILD = $(BUILD)/ssh
SSH_UPSTREAM = $(abspath $(SSH_BUILD))/7b
SSH_SOURCES = $(sort $(wildcard $(SSH_DIR)/src/*.c))
SSH_OBJECTS = $(SSH_SOURCES:$(SSH_DIR)/src/%.c=$(SSH_BUILD)/obj/%.o)
SSH_CFLAGS = -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wshadow -Wno-unused-parameter -fPIC \
	-I$(SSH_DIR)/include -I$(SSH_DIR)/assumed -I$(SSH_DIR)/src -I$(SSH_DIR)/vendor/libssh2/include \
	-I$(SSH_DIR)/vendor/mbedtls/include -I$(SSH_DIR)/vendor/monocypher \
	-I$(SSH_DIR)/mbedtls-config -DMBEDTLS_USER_CONFIG_FILE=\"pam_mbedtls_config.h\" $(OPT) $(SANITIZE) $(CFLAGS)
SSH_RENAME = -include adapters/ssh/ssh_names.h
# The Mbed TLS user config changes the layout of Mbed TLS structures, so it
# (and the flags in these Makefiles) is a prerequisite of every object built
# against Mbed TLS headers: an incremental build must not mix layouts.
SSH_MBED_DEPS = $(SSH_DIR)/mbedtls-config/pam_mbedtls_config.h $(SSH_DIR)/Makefile Makefile
SSH_HEADERS = adapters/ssh/ssh_names.h $(wildcard $(SSH_DIR)/src/*.h $(SSH_DIR)/include/*.h $(SSH_DIR)/assumed/*.h) \
	$(SSH_MBED_DEPS)
SSH_VENDOR = $(SSH_BUILD)/libssh_vendor.a

$(SSH_UPSTREAM)/libpam_ssh_standin.a: $(SSH_MBED_DEPS)
	$(MAKE) -C $(SSH_DIR) BUILD=$(SSH_UPSTREAM) SAN=$(if $(SANITIZE),1,) all $(SSH_UPSTREAM)/libpam_ssh_standin.a

# libssh2 + mbedTLS without Monocypher (the host's ed25519.o holds it whole).
$(SSH_VENDOR): $(SSH_UPSTREAM)/libpam_ssh_standin.a
	rm -f $@ && $(AR) rcs $@ $(SSH_UPSTREAM)/obj/mbedtls/*.o $(SSH_UPSTREAM)/obj/libssh2/*.o

$(SSH_BUILD)/obj/%.o: $(SSH_DIR)/src/%.c $(SSH_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(SSH_CFLAGS) $(SSH_RENAME) -c $< -o $@
$(SSH_BUILD)/obj/terminal_hub_standin.o: $(SSH_DIR)/standin/terminal_hub_standin.c $(SSH_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(SSH_CFLAGS) -c $< -o $@
$(SSH_BUILD)/obj/ssh_core_adapter.o: adapters/ssh/ssh_core_adapter.c adapters/ssh/ssh_core_adapter.h \
		src/core_assumed.h src/wiremap_assumed.h $(SSH_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(SSH_CFLAGS) -Isrc -Iadapters/ssh -c $< -o $@

SSH_CORE_LINK = $(SSH_BUILD)/obj/ssh_core_adapter.o $(SSH_OBJECTS) $(SSH_BUILD)/obj/terminal_hub_standin.o \
	$(GROUP_START) $(LIBRARY) $(SSH_VENDOR) $(GROUP_END)

$(SSH_BUILD)/ssh_core_driver: adapters/ssh/ssh_core_driver.c $(SSH_BUILD)/obj/ssh_core_adapter.o $(SSH_OBJECTS) \
		$(SSH_BUILD)/obj/terminal_hub_standin.o $(LIBRARY) $(SSH_VENDOR)
	$(CC) $(SSH_CFLAGS) $(SSH_RENAME) -DVIA_CORE -Isrc -Iadapters/ssh $< $(SSH_CORE_LINK) -o $@ $(LDFLAGS_ALL) $(LDLIBS)
$(SSH_BUILD)/ssh_standin_driver: adapters/ssh/ssh_core_driver.c $(SSH_UPSTREAM)/libpam_ssh_standin.a
	$(CC) $(SSH_CFLAGS) -I$(SSH_DIR)/standin $< $(SSH_UPSTREAM)/libpam_ssh.a $(SSH_UPSTREAM)/libpam_ssh_standin.a \
		$(SSH_UPSTREAM)/libpam_ssh_vendor.a -o $@ $(LDFLAGS_ALL) -lpthread

ssh-test: $(SSH_BUILD)/ssh_core_driver $(SSH_BUILD)/ssh_standin_driver
	$(SSH_BUILD)/ssh_core_driver > $(SSH_BUILD)/core.txt
	$(SSH_BUILD)/ssh_standin_driver > $(SSH_BUILD)/standin.txt
	@diff $(SSH_BUILD)/standin.txt $(SSH_BUILD)/core.txt && \
		echo "ssh through the core adapter: $$(wc -l < $(SSH_BUILD)/core.txt)/$$(wc -l < $(SSH_BUILD)/standin.txt) lines identical to the stand-ins"

ssh-asan:
	$(MAKE) BUILD=build-asan OPT="-O1 -g" SANITIZE="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined" ssh-test

.PHONY: ssh-test ssh-asan

# Against the real render core (norust/core-integration's core/): both
# adapters compile with -DPAM_HOST_WITH_CORE (core_assumed.h then includes the
# core's pd_runtime.h) and adapters/core_link.c runs the host modules and the
# ssh module through the core's pd_reply and inbox, the ssh module on the
# core's terminal hub. The core and its engine build with the core's Makefile
# under $(BUILD)/core.
#   make core-test CORE_DIR=../../pam-desktop-core-integration/core SSH_DIR=...   (before the merge)
CORE_DIR ?= ../core
CORE_ENGINE_INCLUDE ?= $(CORE_DIR)/../engine/include
CORE_BUILD = $(abspath $(BUILD))/core
CORE_LIBS = $(CORE_BUILD)/libpam_desktop_core.a $(CORE_BUILD)/engine/libpam_desktop_engine.a
CORE_CFLAGS = -DPAM_HOST_WITH_CORE -I$(CORE_DIR)/include -I$(CORE_DIR)/../include -I$(CORE_ENGINE_INCLUDE)

# One recipe builds both libraries. Not a grouped target (`&:`): the GNU
# make 3.81 of macOS reads that as two rules and, with -j, ran the recipe
# twice at once (two `ar` on the same archive).
$(firstword $(CORE_LIBS)):
	$(MAKE) -C $(CORE_DIR) BUILD=$(CORE_BUILD) $(CORE_LIBS)
$(lastword $(CORE_LIBS)): $(firstword $(CORE_LIBS))

$(CORE_BUILD)/host/core_adapter.o: src/core_adapter.c src/core_adapter.h src/core_assumed.h
	@mkdir -p $(dir $@)
	$(CC) $(CORE_CFLAGS) $(CFLAGS_ALL) -D_GNU_SOURCE -c $< -o $@
$(CORE_BUILD)/host/ssh_core_adapter.o: adapters/ssh/ssh_core_adapter.c adapters/ssh/ssh_core_adapter.h \
		src/core_assumed.h $(SSH_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CORE_CFLAGS) $(SSH_CFLAGS) -Isrc -Iinclude -Iadapters/ssh -c $< -o $@

CORE_LINK_SSH = $(if $(wildcard $(SSH_DIR)/src/ssh_module.c),1,)
CORE_LINK_OBJECTS = $(CORE_BUILD)/host/core_adapter.o \
	$(if $(CORE_LINK_SSH),$(CORE_BUILD)/host/ssh_core_adapter.o $(SSH_OBJECTS) $(SSH_VENDOR),)

$(CORE_BUILD)/core_link: adapters/core_link.c $(CORE_LINK_OBJECTS) $(LIBRARY) $(CORE_LIBS)
	$(CC) $(CORE_CFLAGS) $(CFLAGS_ALL) -D_GNU_SOURCE $(if $(CORE_LINK_SSH),-DWITH_SSH -Iadapters/ssh,) $< \
		$(filter %.o,$(CORE_LINK_OBJECTS)) $(GROUP_START) $(LIBRARY) $(CORE_LIBS) \
		$(if $(CORE_LINK_SSH),$(SSH_VENDOR),) $(GROUP_END) -o $@ $(LDFLAGS_ALL) $(LDLIBS)

core-test: $(CORE_BUILD)/core_link
	$(CORE_BUILD)/core_link

.PHONY: core-test

# The pam-desktop executable: the host, the render core, the platform backend
# (GTK 4 here; AppKit and Win32 from their own builds), the host modules and
# the ssh module, linked into one program. adapters/backend_link.c is the
# real pam_backend_run (main.c's is weak). The top-level Makefile calls this
# with the release flags; `make app` alone uses this Makefile's defaults.
BACKEND ?= gtk
BACKEND_DIR = ../backends/$(BACKEND)
BACKEND_BUILD = $(abspath $(BUILD))/$(BACKEND)
BACKEND_LIB ?= $(BACKEND_BUILD)/libpam_desktop_$(BACKEND).a
EXE ?=
BACKEND_MAKEFLAGS ?=
CORE_MAKEFLAGS ?=
GTK_PACKAGES = gtk4 gtk4-x11 xcb pangoft2 fontconfig harfbuzz libpng gstreamer-1.0 gstreamer-video-1.0 gio-unix-2.0
APPKIT_FRAMEWORKS = -framework AppKit -framework QuartzCore -framework CoreText -framework CoreImage \
	-framework Metal -framework AVFoundation -framework AVKit -framework CoreMedia -framework WebKit \
	-framework UserNotifications -framework UniformTypeIdentifiers -framework ImageIO
APP_LIBS = $(if $(filter gtk,$(BACKEND)),$(shell pkg-config --libs $(GTK_PACKAGES)),) \
	$(if $(filter appkit,$(BACKEND)),$(APPKIT_FRAMEWORKS) -fobjc-arc -mmacosx-version-min=12.0,)
# Apple's linker revisits archives by itself and has no --start-group.
ifeq ($(shell uname -s),Darwin)
GROUP_START =
GROUP_END =
BACKEND_LIB = $(BACKEND_BUILD)/libpam_desktop_appkit_app.a
# `override`: the top-level Makefile passes BACKEND_MAKEFLAGS on the command line.
override BACKEND_MAKEFLAGS += OUT=$(BACKEND_BUILD) ARCHS="-arch $(shell uname -m)"
else
GROUP_START = -Wl,--start-group
GROUP_END = -Wl,--end-group
endif

$(BACKEND_LIB): FORCE
	$(MAKE) -C $(BACKEND_DIR) BUILD=$(BACKEND_BUILD) OUT=$(BACKEND_BUILD) CORE_DIR=$(abspath $(CORE_DIR)) \
		ENGINE_DIR=$(abspath $(CORE_DIR)/../engine) $(BACKEND_MAKEFLAGS) $(BACKEND_LIB)

APP_CORE_LIBS: FORCE
	$(MAKE) -C $(CORE_DIR) BUILD=$(CORE_BUILD) $(CORE_MAKEFLAGS) $(CORE_LIBS)

$(CORE_BUILD)/host/backend_link.o: adapters/backend_link.c src/core_adapter.h src/backend_assumed.h $(SSH_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CORE_CFLAGS) $(CFLAGS_ALL) -D_GNU_SOURCE -DPAM_DESKTOP_WITH_SSH -I$(BACKEND_DIR)/include \
		-Iadapters/ssh -c $< -o $@

APP_OBJECTS = $(CORE_BUILD)/host/backend_link.o $(CORE_BUILD)/host/core_adapter.o \
	$(CORE_BUILD)/host/ssh_core_adapter.o $(SSH_OBJECTS)

$(BUILD)/pam-desktop$(EXE): src/main.c APP_CORE_LIBS $(BACKEND_LIB) $(APP_OBJECTS) $(APP_RESOURCES) $(LIBRARY) $(SSH_VENDOR) $(if $(findstring clang,$(CC)),,$(filter %_delay.a,$(DELAY_LIBS)))
	$(CC) $(CFLAGS_ALL) src/main.c $(APP_OBJECTS) $(APP_RESOURCES) $(GROUP_START) $(LIBRARY) $(BACKEND_LIB) $(CORE_LIBS) \
		$(SSH_VENDOR) $(GROUP_END) -o $@ $(LDFLAGS_ALL) $(APP_LIBS) $(LDLIBS)

app: $(BUILD)/pam-desktop$(EXE)

# pam-desktop.exe (mingw-w64, cross): the Windows host (the `windows` sources
# and flags above), the core and its engine built with the same compiler, the
# Win32 backend without its test shim, and the ssh module. WINDOWS_OPT is the
# optimisation of every part (the top-level Makefile adds LTO).
WINDOWS_OPT ?= -O3
WIN32_LIBS = -ld2d1 -ldwrite -ld3d11 -ldxgi -lwindowscodecs -lole32 -loleaut32 -luuid -ldwmapi \
	-lgdi32 -luser32 -lshell32 -lshlwapi -lcomctl32 -luxtheme -lcomdlg32 -limm32 -lruntimeobject -lmfplat \
	-luiautomationcore -loleacc -liphlpapi
windows-app:
	$(MAKE) WINDOWS=1 BUILD=$(WINDOWS_BUILD) CC=$(WINDOWS_CC) AR=$(WINDOWS_AR) BACKEND=win32 EXE=.exe \
		OPT="$(WINDOWS_OPT)" LDFLAGS="-static $(WINDOWS_LDFLAGS)" \
		BACKEND_LIB=$(abspath $(WINDOWS_BUILD))/win32/libpam_desktop_win32_app.a \
		CORE_MAKEFLAGS='CFLAGS="$(WINDOWS_OPT)" ENGINE_OPT="$(WINDOWS_OPT)" EXE=.exe' \
		BACKEND_MAKEFLAGS='CFLAGS="$(WINDOWS_OPT)" ENGINE_INCLUDE=$(abspath $(CORE_DIR)/../engine/include)' \
		$(WINDOWS_BUILD)/pam-desktop.exe
WINDOWS_BUILD ?= build-windows
WINDOWS_LDFLAGS ?= -mwindows -s

FORCE:
.PHONY: app windows-app APP_CORE_LIBS FORCE
