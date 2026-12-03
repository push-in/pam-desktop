# Stage 5g of the render core (C): the terminal emulator (pd_terminal.h) on
# the vendored libvterm parser, and the terminal hub (pam_terminal_hub.h).
#
#   make -f terminal.mk            build/libpam_desktop_terminal.a + build/terminal_driver
#   make -f terminal.mk test       unit tests
#   make -f terminal.mk parity     C side of the Rust parity check (tests/terminal)
#   make -f terminal.mk asan       unit tests and the parity driver under ASan + UBSan + LSan
#   make -f terminal.mk controller        the Terminals controller and its parity driver (needs 5a/5b)
#   make -f terminal.mk controller-asan   the controller scripts under ASan + UBSan + LSan
#
# Separate from core/Makefile (stage 5a) until the stages merge.

CC ?= cc
BUILD ?= build
VTERM = vendor/libvterm

CFLAGS_BASE = -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -D_GNU_SOURCE \
	-Iinclude -I$(VTERM)/include
# libvterm is upstream C99 code: built with its own warnings set.
VTERM_FLAGS = -std=c99 -D_GNU_SOURCE -Wno-unused-parameter -I$(VTERM)/include -I$(VTERM)/src
CFLAGS ?= -O2 -g
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
LIBS = -lm -lpthread

SOURCES = src/terminal_grid.c src/terminal_term.c src/terminal_input.c src/terminal_paint.c src/terminal_hub.c
VTERM_SOURCES = $(wildcard $(VTERM)/src/*.c)
HEADERS = include/pd_terminal.h include/pam_terminal_hub.h src/terminal_internal.h src/terminal_width.inc \
	$(VTERM)/include/vterm.h $(VTERM)/src/vterm_internal.h $(VTERM)/src/parser_vte.inc

OBJECTS = $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SOURCES)) \
	$(patsubst $(VTERM)/src/%.c,$(BUILD)/obj/vterm/%.o,$(VTERM_SOURCES))
SAN_OBJECTS = $(patsubst src/%.c,$(BUILD)/san/%.o,$(SOURCES)) \
	$(patsubst $(VTERM)/src/%.c,$(BUILD)/san/vterm/%.o,$(VTERM_SOURCES))
TEST_SOURCES = $(wildcard tests/terminal/unit/*.c)
RUN_SAN = ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1

all: $(BUILD)/libpam_desktop_terminal.a $(BUILD)/terminal_driver

$(BUILD)/obj/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -c $< -o $@

$(BUILD)/san/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/obj/vterm/%.o: $(VTERM)/src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(VTERM_FLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/san/vterm/%.o: $(VTERM)/src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(VTERM_FLAGS) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/libpam_desktop_terminal.a: $(OBJECTS)
	$(AR) rcs $@ $^

$(BUILD)/terminal_driver: tests/terminal/driver.c $(OBJECTS)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $< $(OBJECTS) $(LIBS)

$(BUILD)/terminal_driver_san: tests/terminal/driver.c $(SAN_OBJECTS)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $< $(SAN_OBJECTS) $(LIBS)

$(BUILD)/terminal_fuzz_san: tests/terminal/fuzz.c $(SAN_OBJECTS)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $< $(SAN_OBJECTS) $(LIBS)

$(BUILD)/terminal_unit: $(TEST_SOURCES) $(OBJECTS)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests/terminal -o $@ $(TEST_SOURCES) $(OBJECTS) $(LIBS)

$(BUILD)/terminal_unit_san: $(TEST_SOURCES) $(SAN_OBJECTS)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests/terminal -o $@ $(TEST_SOURCES) $(SAN_OBJECTS) $(LIBS)

test: $(BUILD)/terminal_unit
	$(BUILD)/terminal_unit

parity: $(BUILD)/terminal_driver $(BUILD)/terminal_driver_san

asan: $(BUILD)/terminal_unit_san $(BUILD)/terminal_driver_san $(BUILD)/terminal_fuzz_san
	$(RUN_SAN) $(BUILD)/terminal_unit_san
	$(RUN_SAN) $(BUILD)/terminal_driver_san tests/terminal/cases/*.case tests/terminal/deviations/*.case > /dev/null
	$(RUN_SAN) $(BUILD)/terminal_fuzz_san 1 20000
	@echo "terminal under ASan/UBSan: clean"

# ---- the Terminals controller (src/terminal_controller.c) -----------------------------------
# It runs on the stage 5a scene and the stage 5b context, which are not on
# this branch yet: their trees are referenced by path, as runtime.mk does.
S5A_CORE ?= ../../pam-desktop-s5a-core/core
S5B_CORE ?= ../../pam-desktop-s5b-runtime/core
ENGINE_DIR ?= ../../pam-native-engine-desktop/engine
BACKEND_INCLUDE ?= ../include
# 5b's include dir only serves its context.c (pd_context.h, identical to
# include/pd_context_5g_assumed.h).
CONTROLLER_FLAGS = -I$(S5A_CORE)/include -I$(ENGINE_DIR)/include -I$(BACKEND_INCLUDE) -idirafter $(S5B_CORE)/include
CONTROLLER_SOURCES = src/terminal_controller.c $(wildcard $(S5A_CORE)/src/*.c) $(S5B_CORE)/src/context.c
CONTROLLER_SCRIPTS = $(wildcard tests/terminal/controller/scripts/*.ctl)

$(BUILD)/terminals_driver: tests/terminal/controller/driver.c $(CONTROLLER_SOURCES) $(OBJECTS)
	$(CC) $(CFLAGS_BASE) $(CONTROLLER_FLAGS) $(CFLAGS) -o $@ $< $(CONTROLLER_SOURCES) $(OBJECTS) $(LIBS)

$(BUILD)/terminals_driver_san: tests/terminal/controller/driver.c $(CONTROLLER_SOURCES) $(SAN_OBJECTS)
	$(CC) $(CFLAGS_BASE) $(CONTROLLER_FLAGS) -O1 -g $(SAN) -o $@ $< $(CONTROLLER_SOURCES) $(SAN_OBJECTS) $(LIBS)

controller: $(BUILD)/terminals_driver

controller-asan: $(BUILD)/terminals_driver_san
	@for script in $(CONTROLLER_SCRIPTS); do \
		$(RUN_SAN) $(BUILD)/terminals_driver_san $$script > /dev/null || exit 1; done
	@echo "terminals controller under ASan/UBSan: clean"

clean:
	rm -rf $(BUILD)

.PHONY: all test parity asan controller controller-asan clean
