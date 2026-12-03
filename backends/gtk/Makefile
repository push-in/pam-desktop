# GTK 4 backend of PAM Desktop, C port of crates/pam-desktop-gtk.
#   make            libpam_desktop_gtk.a
#   make test       builds and runs the ported tests (own dbus-run-session +
#                   xvfb-run -a, never the desktop's session bus)
#   make replay     the trace replay of the parity proof
#   make SAN=1 ...  with ASan + UBSan
# PKG_CONFIG_PATH may point at a sysroot of the GTK 4 -dev packages.

BUILD ?= build
# The C pam_desktop_pixels of stage 2 (pixels/ at the repository root).
PIXELS ?= ../../pixels
# The C core helpers the backend calls (read-only, built here): stage 5f's
# pd_backend_helpers.h and stage 5h's i18n (see include/backend_assumed.h).
CORE5F ?= ../../../pam-desktop-s5f-media/core
CORE5H ?= ../../../pam-desktop-s5h-modules/core
# The shared C engine (pam-native `engine/`, desktop profile of stage 1):
# font_family.rs, and pam_native_protocol.h, which the stage 5f headers
# include. Built read-only into $(BUILD)/engine.
ENGINE_DIR ?= ../../../pam-native-engine-desktop/engine
ENGINE_INCLUDE ?= $(ENGINE_DIR)/include
ENGINE_LIB = $(BUILD)/engine/libpam_desktop_engine.a
PACKAGES = gtk4 gtk4-x11 xcb pangoft2 fontconfig harfbuzz gstreamer-1.0 gstreamer-video-1.0 gio-unix-2.0
CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Wno-missing-field-initializers \
          -Wno-unused-parameter -Werror=implicit-function-declaration -ffp-contract=off -fno-fast-math -fPIC \
          -Iinclude -I$(PIXELS)/include -I$(CORE5F)/include -I$(CORE5H)/include -I$(ENGINE_INCLUDE) \
          $(shell pkg-config --cflags $(PACKAGES))
LDLIBS += $(shell pkg-config --libs $(PACKAGES)) -ldl -lm
CORE_CFLAGS = -std=c11 -D_GNU_SOURCE -O1 -g -ffp-contract=off -fno-fast-math -fPIC -Iinclude \
              -I$(PIXELS)/include -I$(ENGINE_INCLUDE)
ENGINE_SANITIZE =
ifeq ($(SAN),1)
ENGINE_SANITIZE = -fsanitize=address,undefined -fno-omit-frame-pointer
CORE_CFLAGS += -fsanitize=address,undefined -fno-omit-frame-pointer
CFLAGS += -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

SOURCES = $(wildcard src/*.c)
SHIM = shim/core_shim.c shim/core_link_stubs.c
TEST_SOURCES = $(wildcard tests/*.c)
OBJECTS = $(SOURCES:%.c=$(BUILD)/%.o)
SHIM_OBJECTS = $(SHIM:%.c=$(BUILD)/%.o)
TEST_OBJECTS = $(TEST_SOURCES:%.c=$(BUILD)/%.o)
CORE5F_OBJECTS = $(patsubst $(CORE5F)/src/%.c,$(BUILD)/core5f/%.o,$(wildcard $(CORE5F)/src/*.c))
# Only the objects a link needs are taken from the archive.
CORE = $(BUILD)/core5h/i18n.o $(BUILD)/libpam_desktop_core5f.a $(ENGINE_LIB)
REPLAY_SOURCES = $(wildcard replay/*.c)
REPLAY_OBJECTS = $(REPLAY_SOURCES:%.c=$(BUILD)/%.o)

all: $(BUILD)/libpam_desktop_gtk.a

$(BUILD)/%.o: %.c $(wildcard src/*.h include/*.h tests/*.h replay/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/core5f/%.o: $(CORE5F)/src/%.c $(wildcard $(CORE5F)/include/*.h $(CORE5F)/src/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CORE_CFLAGS) -I$(CORE5F)/include -I$(CORE5F)/src -c $< -o $@

$(BUILD)/core5h/i18n.o: $(CORE5H)/src/i18n.c $(wildcard $(CORE5H)/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CORE_CFLAGS) -I$(CORE5H)/include -c $< -o $@

$(BUILD)/libpam_desktop_core5f.a: $(CORE5F_OBJECTS)
	ar rcs $@ $^

$(ENGINE_LIB): $(wildcard $(ENGINE_DIR)/src/*.c $(ENGINE_DIR)/src/*.h $(ENGINE_DIR)/include/*.h)
	$(MAKE) -C $(ENGINE_DIR) PROFILE=desktop BUILD=$(abspath $(BUILD))/engine SANITIZE="$(ENGINE_SANITIZE)" \
		$(abspath $(ENGINE_LIB))

$(BUILD)/libpam_desktop_gtk.a: $(OBJECTS)
	ar rcs $@ $^

$(BUILD)/pixels.o: $(PIXELS)/src/pixels.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/pam-desktop-gtk-tests: $(TEST_OBJECTS) $(OBJECTS) $(SHIM_OBJECTS) $(CORE) $(BUILD)/pixels.o
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

# The C side of the trace parity proof (docs/trace-format.md).
$(BUILD)/pam-desktop-gtk-replay: $(REPLAY_OBJECTS) $(OBJECTS) $(SHIM_OBJECTS) $(CORE) $(BUILD)/pixels.o
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

replay: $(BUILD)/pam-desktop-gtk-replay

# Own D-Bus + own X: the tests must never touch the desktop's session bus
# (on 2026-12-02 they ran out the bus's 1024 fds and took the GNOME session down twice).
test: $(BUILD)/pam-desktop-gtk-tests
	env -u WAYLAND_DISPLAY -u DBUS_SESSION_BUS_ADDRESS dbus-run-session -- xvfb-run -a $(BUILD)/pam-desktop-gtk-tests

clean:
	rm -rf $(BUILD)

.PHONY: all test replay clean
