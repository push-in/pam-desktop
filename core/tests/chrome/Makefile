# Stage 5h chrome parity check (toasts, marquees, error overlay, inspector,
# observers): the C driver, built from core/src and the stage 5a recording
# backend (tests/parity/trace.c). Self-contained so it does not touch
# core/Makefile.
#
#   make driver   $(BUILD)/chrome_driver and $(BUILD)/chrome_driver_san

CC ?= cc
HERE := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
CORE := $(abspath $(HERE)/../..)
ENGINE_INCLUDE ?= $(abspath $(CORE)/../engine/include)
BACKEND_INCLUDE ?= $(abspath $(CORE)/../include)
BUILD ?= $(HERE)build

SOURCES = $(sort $(wildcard $(CORE)/src/*.c)) $(CORE)/tests/parity/trace.c
HEADERS = $(wildcard $(CORE)/include/*.h)
CFLAGS_BASE = -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -D_GNU_SOURCE \
	-I$(CORE)/include -I$(ENGINE_INCLUDE) -I$(BACKEND_INCLUDE)
CFLAGS ?= -O2 -g
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

driver: $(BUILD)/chrome_driver $(BUILD)/chrome_driver_san

$(BUILD)/chrome_driver: $(HERE)driver.c $(SOURCES) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $(HERE)driver.c $(SOURCES) -lm -lpthread

$(BUILD)/chrome_driver_san: $(HERE)driver.c $(SOURCES) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $(HERE)driver.c $(SOURCES) -lm -lpthread

clean:
	rm -rf $(BUILD)

.PHONY: driver clean
