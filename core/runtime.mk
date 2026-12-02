# Stage 5b of the render core (C): worker channel, runtime loop, script
# driver and `.pdt` traces. Builds on the scene/style/props of stage 5a
# (S5A_CORE) and the stage 1 engine (ENGINE_DIR, desktop profile):
#
#   make -f runtime.mk                  build/libpam_desktop_runtime.a + build/trace_driver
#   make -f runtime.mk test             unit tests
#   make -f runtime.mk asan             unit tests and trace_driver under ASan + UBSan + LSan
#
# Windows (mingw-w64, run under Wine):
#   make -f runtime.mk CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar \
#        EXE=.exe LDFLAGS=-static RUN=wine all test
#
# Separate from core/Makefile (stage 5a) until the two stages merge; at that
# point the sources move under one Makefile.

CC ?= cc
S5A_CORE ?= ../../pam-desktop-s5a-core/core
ENGINE_DIR ?= ../../pam-native-engine-desktop/engine
BACKEND_INCLUDE ?= ../include
BUILD ?= build
ENGINE_BUILD ?= $(abspath $(BUILD))/engine
ENGINE_SAN_BUILD ?= $(abspath $(BUILD))/engine-san

CFLAGS_BASE = -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -D_GNU_SOURCE \
	-Iinclude -I$(S5A_CORE)/include -I$(ENGINE_DIR)/include -I$(BACKEND_INCLUDE)
CFLAGS ?= -O2 -g
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
LIBS = -lm -lpthread
LDFLAGS ?=
EXE ?=
RUN ?=

SOURCES = $(wildcard src/*.c)
S5A_SOURCES = $(wildcard $(S5A_CORE)/src/*.c)
HEADERS = $(wildcard include/*.h) $(wildcard $(S5A_CORE)/include/*.h) $(BACKEND_INCLUDE)/pam_desktop_backend.h

OBJECTS = $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SOURCES)) \
	$(patsubst $(S5A_CORE)/src/%.c,$(BUILD)/obj/s5a/%.o,$(S5A_SOURCES))
SAN_OBJECTS = $(patsubst src/%.c,$(BUILD)/san/%.o,$(SOURCES)) \
	$(patsubst $(S5A_CORE)/src/%.c,$(BUILD)/san/s5a/%.o,$(S5A_SOURCES))
ENGINE_LIB = $(ENGINE_BUILD)/libpam_desktop_engine.a
ENGINE_SAN_LIB = $(ENGINE_SAN_BUILD)/libpam_desktop_engine.a
TEST_SOURCES = $(wildcard tests/unit/*.c)

all: $(BUILD)/libpam_desktop_runtime.a $(BUILD)/trace_driver$(EXE)

$(BUILD)/obj/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/s5a/%.o: $(S5A_CORE)/src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -c $< -o $@

$(BUILD)/san/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -c $< -o $@

$(BUILD)/san/s5a/%.o: $(S5A_CORE)/src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -c $< -o $@

$(ENGINE_LIB):
	$(MAKE) -C $(ENGINE_DIR) PROFILE=desktop BUILD=$(ENGINE_BUILD) $(ENGINE_BUILD)/libpam_desktop_engine.a

$(ENGINE_SAN_LIB):
	$(MAKE) -C $(ENGINE_DIR) PROFILE=desktop BUILD=$(ENGINE_SAN_BUILD) OPT="-O1 -g" SANITIZE="$(SAN)" \
		$(ENGINE_SAN_BUILD)/libpam_desktop_engine.a

$(BUILD)/libpam_desktop_runtime.a: $(OBJECTS)
	$(AR) rcs $@ $^

$(BUILD)/trace_driver$(EXE): tools/trace_driver.c $(BUILD)/libpam_desktop_runtime.a $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $< $(BUILD)/libpam_desktop_runtime.a $(ENGINE_LIB) $(LDFLAGS) $(LIBS)

$(BUILD)/trace_driver_san: tools/trace_driver.c $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $< $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

$(BUILD)/runtime_tests$(EXE): $(TEST_SOURCES) $(BUILD)/libpam_desktop_runtime.a $(ENGINE_LIB)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -Itests -o $@ $(TEST_SOURCES) $(BUILD)/libpam_desktop_runtime.a $(ENGINE_LIB) \
		$(LDFLAGS) $(LIBS)

$(BUILD)/runtime_tests_san: $(TEST_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -Itests -o $@ $(TEST_SOURCES) $(SAN_OBJECTS) $(ENGINE_SAN_LIB) $(LIBS)

test: $(BUILD)/runtime_tests$(EXE)
	$(RUN) $(BUILD)/runtime_tests$(EXE)

asan: $(BUILD)/runtime_tests_san $(BUILD)/trace_driver_san
	ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1 $(BUILD)/runtime_tests_san

clean:
	rm -rf $(BUILD)

.PHONY: all test asan clean
