# PAM Desktop render core (C). Portable C11; this Makefile is the Linux/macOS
# driver for development and tests (the product build lives with stage 5h).
#
#   make                 static library build/libpam_desktop_core.a
#   make test            unit tests (C ports of the crate's #[cfg(test)] tests)
#   make asan            unit tests under ASan + UBSan + LSan
#   make parity          C side of the Rust parity check (tests/parity)
#
# ENGINE_INCLUDE: the directory holding pam_native_protocol.h (engine C API).
# BACKEND_INCLUDE: the directory holding pam_desktop_backend.h (stage 3).
# PIXELS_DIR: the pam_desktop_pixels C library (stage 2, include/ and src/).

CC ?= cc
ENGINE_INCLUDE ?= ../engine/include
BACKEND_INCLUDE ?= ../include
PIXELS_DIR ?= ../pixels
BUILD ?= build

CFLAGS_BASE = -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -D_GNU_SOURCE \
	-Iinclude -I$(ENGINE_INCLUDE) -I$(BACKEND_INCLUDE) -I$(PIXELS_DIR)/include
CFLAGS ?= -O2 -g
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

SOURCES = $(wildcard src/*.c)
OBJECTS = $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SOURCES)) $(BUILD)/obj/pixels.o
SAN_OBJECTS = $(patsubst src/%.c,$(BUILD)/san/%.o,$(SOURCES)) $(BUILD)/san/pixels.o
HEADERS = $(wildcard include/*.h) $(wildcard src/*.h) src/unicode_tables.inc
# Stand-ins for the interfaces of other stages (tests/media/stubs.h).
STUB_SOURCES = tests/media/stubs.c tests/media/context_5b.c
TEST_SOURCES = $(wildcard tests/unit/*.c) $(STUB_SOURCES)
PARITY_SOURCES = tests/parity/driver.c tests/parity/trace.c $(STUB_SOURCES)
TEST_INCLUDES = -Itests -Isrc

all: $(BUILD)/libpam_desktop_core.a

$(BUILD)/obj/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -c $< -o $@

$(BUILD)/san/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/obj/pixels.o: $(PIXELS_DIR)/src/pixels.c $(PIXELS_DIR)/include/pam_desktop_pixels.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -c $< -o $@

$(BUILD)/san/pixels.o: $(PIXELS_DIR)/src/pixels.c $(PIXELS_DIR)/include/pam_desktop_pixels.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/libpam_desktop_core.a: $(OBJECTS)
	$(AR) rcs $@ $^

$(BUILD)/unit_tests: $(TEST_SOURCES) $(OBJECTS) tests/parity/trace.c
	$(CC) $(CFLAGS_BASE) $(CFLAGS) $(TEST_INCLUDES) -o $@ $(TEST_SOURCES) tests/parity/trace.c $(OBJECTS) -lm -lpthread

$(BUILD)/unit_tests_san: $(TEST_SOURCES) $(SAN_OBJECTS) tests/parity/trace.c
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) $(TEST_INCLUDES) -o $@ $(TEST_SOURCES) tests/parity/trace.c $(SAN_OBJECTS) -lm -lpthread

$(BUILD)/parity_driver: $(PARITY_SOURCES) tests/parity/driver_media.c $(OBJECTS)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) $(TEST_INCLUDES) -o $@ $(PARITY_SOURCES) $(OBJECTS) -lm -lpthread

$(BUILD)/parity_driver_san: $(PARITY_SOURCES) tests/parity/driver_media.c $(SAN_OBJECTS)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) $(TEST_INCLUDES) -o $@ $(PARITY_SOURCES) $(SAN_OBJECTS) -lm -lpthread

test: $(BUILD)/unit_tests
	$(BUILD)/unit_tests

asan: $(BUILD)/unit_tests_san $(BUILD)/parity_driver_san
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $(BUILD)/unit_tests_san
	python3 tests/parity/gen_cases.py include/pd_keys.h 7 3000 > $(BUILD)/asan_cases.txt
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $(BUILD)/parity_driver_san < $(BUILD)/asan_cases.txt > $(BUILD)/asan_out.txt
	python3 tests/parity/gen_media_cases.py include/pd_keys.h 7 1500 > $(BUILD)/asan_media_cases.txt
	rm -rf $(BUILD)/asan_sandbox && mkdir -p $(BUILD)/asan_sandbox/data/pam-files/dir $(BUILD)/asan_sandbox/assets
	printf PNG > $(BUILD)/asan_sandbox/data/pam-files/a.png && printf MP4 > $(BUILD)/asan_sandbox/data/pam-files/clip.mp4
	PD_MEDIA_SANDBOX=$(abspath $(BUILD))/asan_sandbox ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $(BUILD)/parity_driver_san < $(BUILD)/asan_media_cases.txt > $(BUILD)/asan_media_out.txt
	@echo "parity driver under ASan/UBSan: clean"

parity: $(BUILD)/parity_driver $(BUILD)/parity_driver_san

clean:
	rm -rf $(BUILD)

.PHONY: all test asan parity clean
