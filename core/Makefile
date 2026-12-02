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

CC ?= cc
ENGINE_INCLUDE ?= ../engine/include
BACKEND_INCLUDE ?= ../include
BUILD ?= build

CFLAGS_BASE = -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -D_GNU_SOURCE \
	-Iinclude -I$(ENGINE_INCLUDE) -I$(BACKEND_INCLUDE)
CFLAGS ?= -O2 -g
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

SOURCES = $(wildcard src/*.c)
OBJECTS = $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SOURCES))
SAN_OBJECTS = $(patsubst src/%.c,$(BUILD)/san/%.o,$(SOURCES))
HEADERS = $(wildcard include/*.h) src/unicode_tables.inc
TEST_SOURCES = $(wildcard tests/unit/*.c)
PARITY_SOURCES = tests/parity/driver.c tests/parity/trace.c
PARITY_INCLUDES = tests/parity/presenters.inc

all: $(BUILD)/libpam_desktop_core.a

$(BUILD)/obj/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -c $< -o $@

$(BUILD)/san/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/libpam_desktop_core.a: $(OBJECTS)
	$(AR) rcs $@ $^

$(BUILD)/unit_tests: $(TEST_SOURCES) $(OBJECTS) tests/parity/trace.c $(HEADERS)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests -o $@ $(TEST_SOURCES) tests/parity/trace.c $(OBJECTS) -lm -lpthread

$(BUILD)/unit_tests_san: $(TEST_SOURCES) $(SAN_OBJECTS) tests/parity/trace.c $(HEADERS)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests -o $@ $(TEST_SOURCES) tests/parity/trace.c $(SAN_OBJECTS) -lm -lpthread

$(BUILD)/parity_driver: $(PARITY_SOURCES) $(PARITY_INCLUDES) $(OBJECTS)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests -o $@ $(PARITY_SOURCES) $(OBJECTS) -lm -lpthread

$(BUILD)/parity_driver_san: $(PARITY_SOURCES) $(PARITY_INCLUDES) $(SAN_OBJECTS)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests -o $@ $(PARITY_SOURCES) $(SAN_OBJECTS) -lm -lpthread

test: $(BUILD)/unit_tests
	$(BUILD)/unit_tests

asan: $(BUILD)/unit_tests_san $(BUILD)/parity_driver_san
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $(BUILD)/unit_tests_san
	python3 tests/parity/gen_cases.py include/pd_keys.h 7 3000 > $(BUILD)/asan_cases.txt
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $(BUILD)/parity_driver_san < $(BUILD)/asan_cases.txt > $(BUILD)/asan_out.txt
	python3 tests/parity/gen_presenter_cases.py include/pd_keys.h 7 150 > $(BUILD)/asan_presenter_cases.txt
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 $(BUILD)/parity_driver_san < $(BUILD)/asan_presenter_cases.txt > $(BUILD)/asan_presenter_out.txt
	@echo "parity driver under ASan/UBSan: clean"

parity: $(BUILD)/parity_driver $(BUILD)/parity_driver_san

clean:
	rm -rf $(BUILD)

.PHONY: all test asan parity clean
