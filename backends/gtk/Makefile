# GTK 4 backend of PAM Desktop, C port of crates/pam-desktop-gtk.
#   make            libpam_desktop_gtk.a
#   make test       builds and runs the ported tests (own dbus-run-session +
#                   xvfb-run -a, never the desktop's session bus)
#   make replay     the trace replay of the parity proof
#   make SAN=1 ...  with ASan + UBSan
#   make RELEASE=1  optimized like the Rust release profile (LTO, no
#                   interposition, unused sections dropped, stripped)
# PKG_CONFIG_PATH may point at a sysroot of the GTK 4 -dev packages.

BUILD ?= build
# The C pam_desktop_pixels of stage 2 (pixels/ at the repository root).
PIXELS ?= ../../pixels
# The integrated C core (core/ at the repository root): the helpers the
# backend calls on core values (pd_backend_helpers.h, pd_i18n.h,
# pd_core_modules.h) and the runtime services. Built here into
# $(BUILD)/core/libpam_desktop_core.a with this build's flags.
CORE_DIR ?= ../../core
VTERM = $(CORE_DIR)/vendor/libvterm
# The shared C engine (pam-native `engine/`, desktop profile of stage 1):
# font_family.rs, and pam_native_protocol.h, which the core headers
# include. Built read-only into $(BUILD)/engine.
ENGINE_DIR ?= ../../engine
ENGINE_INCLUDE ?= $(ENGINE_DIR)/include
ENGINE_LIB = $(BUILD)/engine/libpam_desktop_engine.a
PACKAGES = gtk4 gtk4-x11 xcb pangoft2 fontconfig harfbuzz libpng gstreamer-1.0 gstreamer-video-1.0 gio-unix-2.0
CC ?= cc
AR = ar
ifeq ($(RELEASE),1)
CFLAGS ?= -O3
RELEASE_FLAGS = -flto=auto -ffat-lto-objects -fno-semantic-interposition -fno-plt -ffunction-sections -fdata-sections
CFLAGS += $(RELEASE_FLAGS)
STRIP ?= -s
LDFLAGS += -O3 $(RELEASE_FLAGS) -Wl,-O1,--as-needed,--gc-sections $(STRIP)
AR = gcc-ar
endif
CFLAGS ?= -O3 -g
CFLAGS += -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Wno-missing-field-initializers \
          -Wno-unused-parameter -Werror=implicit-function-declaration -ffp-contract=off -fno-fast-math -fPIC \
          -Iinclude -I$(PIXELS)/include -I$(CORE_DIR)/include -I../../include -I$(ENGINE_INCLUDE) \
          $(shell pkg-config --cflags $(PACKAGES))
LDLIBS += $(shell pkg-config --libs $(PACKAGES)) -ldl -lm -lpthread
CORE_CFLAGS = -std=c11 -D_GNU_SOURCE -O3 -g -ffp-contract=off -fno-fast-math -fPIC -Wno-unused-parameter \
              -I$(CORE_DIR)/include -I$(CORE_DIR)/src -I../../include -I$(PIXELS)/include -I$(ENGINE_INCLUDE) \
              -I$(VTERM)/include
VTERM_CFLAGS = -std=c99 -D_GNU_SOURCE -O3 -g -fPIC -Wno-unused-parameter -I$(VTERM)/include -I$(VTERM)/src
ifeq ($(RELEASE),1)
CORE_CFLAGS += $(RELEASE_FLAGS)
VTERM_CFLAGS += $(RELEASE_FLAGS)
endif
ENGINE_SANITIZE =
ifeq ($(SAN),1)
ENGINE_SANITIZE = -fsanitize=address,undefined -fno-omit-frame-pointer
CORE_CFLAGS += -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
VTERM_CFLAGS += -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

SOURCES = $(wildcard src/*.c)
TEST_SOURCES = $(wildcard tests/*.c)
OBJECTS = $(SOURCES:%.c=$(BUILD)/%.o)
TEST_OBJECTS = $(TEST_SOURCES:%.c=$(BUILD)/%.o)
CORE_OBJECTS = $(patsubst $(CORE_DIR)/src/%.c,$(BUILD)/core/%.o,$(wildcard $(CORE_DIR)/src/*.c)) \
               $(patsubst $(VTERM)/src/%.c,$(BUILD)/core/vterm/%.o,$(wildcard $(VTERM)/src/*.c))
# Only the objects a link needs are taken from the archives.
CORE = $(BUILD)/core/libpam_desktop_core.a $(ENGINE_LIB)
REPLAY_SOURCES = $(wildcard replay/*.c)
REPLAY_OBJECTS = $(REPLAY_SOURCES:%.c=$(BUILD)/%.o)

all: $(BUILD)/libpam_desktop_gtk.a

$(BUILD)/%.o: %.c $(wildcard src/*.h include/*.h tests/*.h replay/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/core/%.o: $(CORE_DIR)/src/%.c $(wildcard $(CORE_DIR)/include/*.h $(CORE_DIR)/src/*.h $(CORE_DIR)/src/*.inc)
	@mkdir -p $(dir $@)
	$(CC) $(CORE_CFLAGS) -c $< -o $@

$(BUILD)/core/vterm/%.o: $(VTERM)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(VTERM_CFLAGS) -c $< -o $@

$(BUILD)/core/libpam_desktop_core.a: $(CORE_OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

# _DEFAULT_SOURCE: the engine's font_metrics.c calls realpath() under
# _POSIX_C_SOURCE alone, where glibc does not declare it (an implicit int
# that truncates the pointer; an error with GCC 14).
$(ENGINE_LIB): $(wildcard $(ENGINE_DIR)/src/*.c $(ENGINE_DIR)/src/*.h $(ENGINE_DIR)/include/*.h)
	$(MAKE) -C $(ENGINE_DIR) PROFILE=desktop BUILD=$(abspath $(BUILD))/engine SANITIZE="$(ENGINE_SANITIZE)" \
		CFLAGS="-g -D_DEFAULT_SOURCE" \
		$(abspath $(ENGINE_LIB))

$(BUILD)/libpam_desktop_gtk.a: $(OBJECTS)
	$(AR) rcs $@ $^

$(BUILD)/pixels.o: $(PIXELS)/src/pixels.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/pam-desktop-gtk-tests: $(TEST_OBJECTS) $(OBJECTS) $(CORE) $(BUILD)/pixels.o
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

# The C side of the trace parity proof (docs/trace-format.md).
$(BUILD)/pam-desktop-gtk-replay: $(REPLAY_OBJECTS) $(OBJECTS) $(CORE) $(BUILD)/pixels.o
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

replay: $(BUILD)/pam-desktop-gtk-replay

# Own D-Bus + own X: the tests must never touch the desktop's session bus
# (on 2026-12-02 they ran out the bus's 1024 fds and took the GNOME session down twice).
# SAN=1: LeakSanitizer ignores fontconfig's and Xlib's process-lifetime caches.
TEST_ENV = $(if $(filter 1,$(SAN)),LSAN_OPTIONS=suppressions=$(abspath tests/lsan.supp):print_suppressions=0)
test: $(BUILD)/pam-desktop-gtk-tests
	env -u WAYLAND_DISPLAY -u DBUS_SESSION_BUS_ADDRESS $(TEST_ENV) dbus-run-session -- xvfb-run -a $(BUILD)/pam-desktop-gtk-tests

clean:
	rm -rf $(BUILD)

.PHONY: all test replay clean
