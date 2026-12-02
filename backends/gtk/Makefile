# GTK 4 backend of PAM Desktop, C port of crates/pam-desktop-gtk.
#   make            libpam_desktop_gtk.a
#   make test       builds and runs the ported tests (run under xvfb-run -a,
#                   WAYLAND_DISPLAY unset)
#   make replay     the trace replay of the parity proof
#   make SAN=1 ...  with ASan + UBSan
# PKG_CONFIG_PATH may point at a sysroot of the GTK 4 -dev packages.

BUILD ?= build
# The C pam_desktop_pixels of stage 2 (pixels/ at the repository root).
PIXELS ?= ../../pixels
PACKAGES = gtk4 gtk4-x11 xcb pangoft2 fontconfig harfbuzz gstreamer-1.0 gstreamer-video-1.0 gio-unix-2.0
CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Wno-missing-field-initializers \
          -Wno-unused-parameter -Werror=implicit-function-declaration -ffp-contract=off -fno-fast-math -fPIC \
          -I$(PIXELS)/include $(shell pkg-config --cflags $(PACKAGES))
LDLIBS += $(shell pkg-config --libs $(PACKAGES)) -ldl -lm
ifeq ($(SAN),1)
CFLAGS += -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

SOURCES = $(wildcard src/*.c)
SHIM = shim/core_shim.c
TEST_SOURCES = $(wildcard tests/*.c)
OBJECTS = $(SOURCES:%.c=$(BUILD)/%.o)
SHIM_OBJECTS = $(SHIM:%.c=$(BUILD)/%.o)
TEST_OBJECTS = $(TEST_SOURCES:%.c=$(BUILD)/%.o)
REPLAY_SOURCES = $(wildcard replay/*.c)
REPLAY_OBJECTS = $(REPLAY_SOURCES:%.c=$(BUILD)/%.o)

all: $(BUILD)/libpam_desktop_gtk.a

$(BUILD)/%.o: %.c $(wildcard src/*.h include/*.h tests/*.h replay/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/libpam_desktop_gtk.a: $(OBJECTS)
	ar rcs $@ $^

$(BUILD)/pixels.o: $(PIXELS)/src/pixels.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/pam-desktop-gtk-tests: $(TEST_OBJECTS) $(OBJECTS) $(SHIM_OBJECTS) $(BUILD)/pixels.o
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

# The C side of the trace parity proof (docs/trace-format.md).
$(BUILD)/pam-desktop-gtk-replay: $(REPLAY_OBJECTS) $(OBJECTS) $(SHIM_OBJECTS) $(BUILD)/pixels.o
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

replay: $(BUILD)/pam-desktop-gtk-replay

test: $(BUILD)/pam-desktop-gtk-tests
	$(BUILD)/pam-desktop-gtk-tests

clean:
	rm -rf $(BUILD)

.PHONY: all test replay clean
