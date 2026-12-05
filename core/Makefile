# PAM Desktop render core (C). Portable C11; this Makefile is the Linux/macOS
# driver for development and tests (the product build lives with stage 5h).
#
#   make                 build/libpam_desktop_core.a + build/trace_driver
#   make test            every unit test binary
#   make asan            the unit tests and the parity drivers under ASan + UBSan + LSan
#   make parity          C side of the Rust parity checks (tests/parity)
#
# Windows (mingw-w64, run under Wine): the runtime and its tests
#   make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar EXE=.exe LDFLAGS=-static RUN=wine runtime-test
#
# ENGINE_DIR: the shared C engine (pam-native `engine/`, desktop profile).
# BACKEND_INCLUDE: the directory holding pam_desktop_backend.h (stage 3).
# PIXELS_DIR: the pam_desktop_pixels C library (stage 2, include/ and src/).

CC ?= cc
ENGINE_DIR ?= ../engine
ENGINE_INCLUDE ?= $(ENGINE_DIR)/include
BACKEND_INCLUDE ?= ../include
PIXELS_DIR ?= ../pixels
BUILD ?= build
ENGINE_BUILD ?= $(abspath $(BUILD))/engine
ENGINE_SAN_BUILD ?= $(abspath $(BUILD))/engine-san
# Release optimisation of the engine (its own default is -O2).
ENGINE_OPT ?= -O3

CFLAGS_BASE = -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -D_GNU_SOURCE \
	-Iinclude -I$(ENGINE_INCLUDE) -I$(BACKEND_INCLUDE) -I$(PIXELS_DIR)/include -I$(VTERM)/include
CFLAGS ?= -O3 -g
# libvterm (stage 5g's terminal parser) is upstream C99 code, built with its own flags.
VTERM = vendor/libvterm
VTERM_FLAGS = -std=c99 -D_GNU_SOURCE -Wno-unused-parameter -I$(VTERM)/include -I$(VTERM)/src
VTERM_SOURCES = $(wildcard $(VTERM)/src/*.c)
VTERM_HEADERS = $(VTERM)/include/vterm.h $(VTERM)/src/vterm_internal.h $(wildcard $(VTERM)/src/*.inc) \
	$(wildcard $(VTERM)/src/encoding/*.inc)
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
# LeakSanitizer does not run on macOS (Apple's ASan has no leak checker).
DETECT_LEAKS = $(if $(filter Darwin,$(shell uname -s)),0,1)
RUN_SAN = ASAN_OPTIONS=detect_leaks=$(DETECT_LEAKS):abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
LIBS = -lm -lpthread $(if $(filter .exe,$(EXE)),-liphlpapi -lbcrypt -lws2_32)
LDFLAGS ?=
EXE ?=
RUN ?=

SOURCES = $(wildcard src/*.c)
OBJECTS = $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SOURCES)) $(BUILD)/obj/pixels.o \
	$(patsubst $(VTERM)/src/%.c,$(BUILD)/obj/vterm/%.o,$(VTERM_SOURCES))
SAN_OBJECTS = $(patsubst src/%.c,$(BUILD)/san/%.o,$(SOURCES)) $(BUILD)/san/pixels.o \
	$(patsubst $(VTERM)/src/%.c,$(BUILD)/san/vterm/%.o,$(VTERM_SOURCES))
HEADERS = $(wildcard include/*.h) $(wildcard src/*.h) $(wildcard src/*.inc) $(BACKEND_INCLUDE)/pam_desktop_backend.h
ENGINE_LIB = $(ENGINE_BUILD)/libpam_desktop_engine.a
ENGINE_SAN_LIB = $(ENGINE_SAN_BUILD)/libpam_desktop_engine.a
CORE_LIB = $(BUILD)/libpam_desktop_core.a

TEST_SOURCES = $(wildcard tests/unit/*.c)
RUNTIME_TEST_SOURCES = $(wildcard tests/runtime/*.c)
PARITY_SOURCES = tests/parity/driver.c tests/parity/trace.c
PARITY_INCLUDES = tests/parity/presenters.inc tests/parity/driver_media.c tests/parity/controllers.inc.c \
	tests/parity/trace.h
TERMINAL_UNIT_SOURCES = $(wildcard tests/terminal/unit/*.c)
TERMINAL_SCRIPTS = $(wildcard tests/terminal/controller/scripts/*.ctl)
TEXT_UNIT_SOURCES = tests/text/unit_text.c tests/text/harness.c
TEXT_DRIVER_SOURCES = tests/text/driver.c tests/text/harness.c

all: $(CORE_LIB) $(BUILD)/trace_driver$(EXE)

$(BUILD)/obj/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -c $< -o $@

$(BUILD)/san/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/obj/vterm/%.o: $(VTERM)/src/%.c $(VTERM_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(VTERM_FLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/san/vterm/%.o: $(VTERM)/src/%.c $(VTERM_HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(VTERM_FLAGS) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/obj/pixels.o: $(PIXELS_DIR)/src/pixels.c $(PIXELS_DIR)/include/pam_desktop_pixels.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -c $< -o $@

$(BUILD)/san/pixels.o: $(PIXELS_DIR)/src/pixels.c $(PIXELS_DIR)/include/pam_desktop_pixels.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -c $< -o $@

$(ENGINE_LIB):
	$(MAKE) -C $(ENGINE_DIR) PROFILE=desktop BUILD=$(ENGINE_BUILD) OPT="$(ENGINE_OPT)" $(ENGINE_BUILD)/libpam_desktop_engine.a

$(ENGINE_SAN_LIB):
	$(MAKE) -C $(ENGINE_DIR) PROFILE=desktop BUILD=$(ENGINE_SAN_BUILD) OPT="-O1 -g" SANITIZE="$(SAN)" \
		$(ENGINE_SAN_BUILD)/libpam_desktop_engine.a

$(CORE_LIB): $(OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

# ---- the trace driver (tools/trace_driver.c) ------------------------------------------

$(BUILD)/trace_driver$(EXE): tools/trace_driver.c $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $< $(CORE_LIB) $(ENGINE_LIB) $(LDFLAGS) $(LIBS)

$(BUILD)/trace_driver_san: tools/trace_driver.c $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $< $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

# ---- unit tests ------------------------------------------------------------------------

$(BUILD)/unit_tests: $(TEST_SOURCES) tests/parity/trace.c $(CORE_LIB) $(ENGINE_LIB) $(HEADERS)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests -Isrc -o $@ $(TEST_SOURCES) tests/parity/trace.c $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/unit_tests_san: $(TEST_SOURCES) tests/parity/trace.c $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(HEADERS)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests -Isrc -o $@ $(TEST_SOURCES) tests/parity/trace.c $(SAN_OBJECTS) \
		$(ENGINE_SAN_LIB) $(LIBS)

$(BUILD)/runtime_tests$(EXE): $(RUNTIME_TEST_SOURCES) $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests -o $@ $(RUNTIME_TEST_SOURCES) $(CORE_LIB) $(ENGINE_LIB) $(LDFLAGS) $(LIBS)

$(BUILD)/runtime_tests_san: $(RUNTIME_TEST_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests -o $@ $(RUNTIME_TEST_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

# ---- parity drivers --------------------------------------------------------------------

$(BUILD)/parity_driver: $(PARITY_SOURCES) $(PARITY_INCLUDES) $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests -Isrc -o $@ $(PARITY_SOURCES) $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/parity_driver_san: $(PARITY_SOURCES) $(PARITY_INCLUDES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests -Isrc -o $@ $(PARITY_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

# stage 5e: inputs, selection and text layouts (tests/text, run_parity.sh)
$(BUILD)/text_unit: $(TEXT_UNIT_SOURCES) tests/text/harness.h $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests/text -o $@ $(TEXT_UNIT_SOURCES) $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/text_unit_san: $(TEXT_UNIT_SOURCES) tests/text/harness.h $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests/text -o $@ $(TEXT_UNIT_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

$(BUILD)/text_driver: $(TEXT_DRIVER_SOURCES) tests/text/harness.h $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests/text -o $@ $(TEXT_DRIVER_SOURCES) $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/text_driver_san: $(TEXT_DRIVER_SOURCES) tests/text/harness.h $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests/text -o $@ $(TEXT_DRIVER_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

# stage 5g: the terminal (tests/terminal: unit tests, the emulator's parity
# driver and fuzzer, the Terminals controller's parity driver)
$(BUILD)/terminal_unit: $(TERMINAL_UNIT_SOURCES) $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests/terminal -o $@ $(TERMINAL_UNIT_SOURCES) $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/terminal_unit_san: $(TERMINAL_UNIT_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests/terminal -o $@ $(TERMINAL_UNIT_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

$(BUILD)/terminal_driver: tests/terminal/driver.c $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $< $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/terminal_driver_san: tests/terminal/driver.c $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $< $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

$(BUILD)/terminal_fuzz_san: tests/terminal/fuzz.c $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $< $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

$(BUILD)/terminals_driver: tests/terminal/controller/driver.c $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $< $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/terminals_driver_san: tests/terminal/controller/driver.c $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $< $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

# stage 5h: the modules and the chrome controllers (tests/modules, tests/chrome, fixtures.sh)
$(BUILD)/modules_driver: tests/modules/driver.c tests/modules/net_commands.inc $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $< $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/modules_driver_san: tests/modules/driver.c tests/modules/net_commands.inc $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $< $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

$(BUILD)/chrome_driver: tests/chrome/driver.c tests/parity/trace.c $(CORE_LIB) $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ tests/chrome/driver.c tests/parity/trace.c $(CORE_LIB) $(ENGINE_LIB) $(LIBS)

$(BUILD)/chrome_driver_san: tests/chrome/driver.c tests/parity/trace.c $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ tests/chrome/driver.c tests/parity/trace.c $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

# ---- targets ---------------------------------------------------------------------------

test: $(BUILD)/unit_tests $(BUILD)/runtime_tests$(EXE) $(BUILD)/text_unit $(BUILD)/terminal_unit
	$(BUILD)/unit_tests
	$(BUILD)/text_unit
	$(BUILD)/terminal_unit
	$(RUN) $(BUILD)/runtime_tests$(EXE)

runtime-test: $(BUILD)/trace_driver$(EXE) $(BUILD)/runtime_tests$(EXE)
	$(RUN) $(BUILD)/runtime_tests$(EXE)

asan: $(BUILD)/unit_tests_san $(BUILD)/runtime_tests_san $(BUILD)/parity_driver_san $(BUILD)/trace_driver_san \
		$(BUILD)/text_unit_san $(BUILD)/text_driver_san $(BUILD)/terminal_unit_san $(BUILD)/terminal_driver_san \
		$(BUILD)/terminal_fuzz_san $(BUILD)/terminals_driver_san $(BUILD)/modules_driver_san $(BUILD)/chrome_driver_san
	$(RUN_SAN) $(BUILD)/unit_tests_san
	$(RUN_SAN) $(BUILD)/text_unit_san
	$(RUN_SAN) $(BUILD)/terminal_unit_san
	python3 tests/terminal/tools/gen_streams.py
	$(RUN_SAN) $(BUILD)/terminal_driver_san tests/terminal/cases/*.case tests/terminal/deviations/*.case > /dev/null
	$(RUN_SAN) $(BUILD)/terminal_fuzz_san 1 20000
	@for script in $(TERMINAL_SCRIPTS); do \
		$(RUN_SAN) $(BUILD)/terminals_driver_san $$script > /dev/null || exit 1; done
	python3 tests/text/gen_cases.py include/pd_keys.h 7 300 > $(BUILD)/asan_text_cases.txt
	env -u LC_ALL -u LC_NUMERIC LANG=pt_BR.UTF-8 $(RUN_SAN) $(BUILD)/text_driver_san < $(BUILD)/asan_text_cases.txt > $(BUILD)/asan_text_out.txt
	$(RUN_SAN) $(BUILD)/runtime_tests_san
	python3 tests/parity/gen_cases.py include/pd_keys.h 7 3000 > $(BUILD)/asan_cases.txt
	$(RUN_SAN) $(BUILD)/parity_driver_san < $(BUILD)/asan_cases.txt > $(BUILD)/asan_out.txt
	python3 tests/parity/gen_presenter_cases.py include/pd_keys.h 7 150 > $(BUILD)/asan_presenter_cases.txt
	$(RUN_SAN) $(BUILD)/parity_driver_san < $(BUILD)/asan_presenter_cases.txt > $(BUILD)/asan_presenter_out.txt
	python3 tests/parity/gen_media_cases.py include/pd_keys.h 7 1500 > $(BUILD)/asan_media_cases.txt
	rm -rf $(BUILD)/asan_sandbox && mkdir -p $(BUILD)/asan_sandbox/data/pam-files/dir $(BUILD)/asan_sandbox/assets
	printf PNG > $(BUILD)/asan_sandbox/data/pam-files/a.png && printf MP4 > $(BUILD)/asan_sandbox/data/pam-files/clip.mp4
	PD_MEDIA_SANDBOX=$(abspath $(BUILD))/asan_sandbox $(RUN_SAN) $(BUILD)/parity_driver_san < $(BUILD)/asan_media_cases.txt > $(BUILD)/asan_media_out.txt
	python3 tests/parity/gen_controllers.py include/pd_keys.h 7 120 > $(BUILD)/asan_sessions.txt
	$(RUN_SAN) $(BUILD)/parity_driver_san < $(BUILD)/asan_sessions.txt > $(BUILD)/asan_sessions_out.txt
	tests/fixtures.sh check modules $(BUILD)/modules_driver_san $(BUILD)/asan_modules
	tests/fixtures.sh check chrome $(BUILD)/chrome_driver_san $(BUILD)/asan_chrome
	@echo "parity driver under ASan/UBSan: clean"

parity: $(BUILD)/parity_driver $(BUILD)/parity_driver_san $(BUILD)/text_driver $(BUILD)/text_driver_san \
		$(BUILD)/terminal_driver $(BUILD)/terminal_driver_san $(BUILD)/terminals_driver $(BUILD)/terminals_driver_san \
		$(BUILD)/modules_driver $(BUILD)/modules_driver_san $(BUILD)/chrome_driver $(BUILD)/chrome_driver_san

clean:
	rm -rf $(BUILD)

.PHONY: all test runtime-test asan parity clean
