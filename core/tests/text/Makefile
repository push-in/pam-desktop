# Stage 5e of the render core (inputs, input format, selection, text layout):
# unit tests (C ports of the crate's tests) and the C side of the Rust parity
# check. Self-contained so it does not touch core/Makefile (stage 5a).
#
#   make test     unit tests
#   make asan     unit tests and a parity run under ASan + UBSan + LSan
#   make driver   build/parity_driver (+ _san), reads cases on stdin
#
# CORE: the core/ tree providing the stage 5a modules (scene, props, text,
#   style, wiremap, hash, unicode). After the merge this is ../.. itself.
# ENGINE_INCLUDE: pam_native_protocol.h (shared C engine).
# BACKEND_INCLUDE: pam_desktop_backend.h (stage 3).

CC ?= cc
HERE := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
S5E := $(abspath $(HERE)/../..)
CORE ?= $(S5E)
ENGINE_INCLUDE ?= $(abspath $(S5E)/../../pam-native-engine-desktop/engine/include)
BACKEND_INCLUDE ?= $(abspath $(S5E)/../include)
BUILD ?= $(HERE)build

S5E_FILES = ctx_assumed.c input_config.c input_format.c inputs.c selection.c textlayout.c
SOURCES = $(sort $(wildcard $(CORE)/src/*.c) $(addprefix $(S5E)/src/,$(S5E_FILES)))
HEADERS = $(wildcard $(CORE)/include/*.h) $(wildcard $(S5E)/include/*.h)

CFLAGS_BASE = -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -D_GNU_SOURCE \
	-I$(S5E)/include -I$(CORE)/include -I$(ENGINE_INCLUDE) -I$(BACKEND_INCLUDE) -I$(HERE)
CFLAGS ?= -O2 -g
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

UNIT = $(HERE)unit_text.c $(HERE)harness.c
DRIVER = $(HERE)driver.c $(HERE)harness.c

all: $(BUILD)/unit_text $(BUILD)/parity_driver

$(BUILD)/unit_text: $(UNIT) $(SOURCES) $(HEADERS) $(HERE)harness.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $(UNIT) $(SOURCES) -lm

$(BUILD)/unit_text_san: $(UNIT) $(SOURCES) $(HEADERS) $(HERE)harness.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $(UNIT) $(SOURCES) -lm

$(BUILD)/parity_driver: $(DRIVER) $(SOURCES) $(HEADERS) $(HERE)harness.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $(DRIVER) $(SOURCES) -lm

$(BUILD)/parity_driver_san: $(DRIVER) $(SOURCES) $(HEADERS) $(HERE)harness.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $(DRIVER) $(SOURCES) -lm

test: $(BUILD)/unit_text
	$(BUILD)/unit_text

driver: $(BUILD)/parity_driver $(BUILD)/parity_driver_san

asan: $(BUILD)/unit_text_san
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1 $(BUILD)/unit_text_san

clean:
	rm -rf $(BUILD)

.PHONY: all test driver asan clean
