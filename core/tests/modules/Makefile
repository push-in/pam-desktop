# Stage 5h parity check (core modules, i18n, module support): the C driver.
# Self-contained so it does not touch core/Makefile.
#
#   make driver   $(BUILD)/parity_driver and $(BUILD)/parity_driver_san
#   make run      seeds 1..4 against the Rust recorder (RECORDER=...)
#
# ENGINE_INCLUDE: pam_native_protocol.h (shared C engine).

CC ?= cc
HERE := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
CORE := $(abspath $(HERE)/../..)
ENGINE_INCLUDE ?= $(abspath $(CORE)/../engine/include)
BACKEND_INCLUDE ?= $(abspath $(CORE)/../include)
BUILD ?= $(HERE)build

SOURCES = $(sort $(wildcard $(CORE)/src/*.c))
HEADERS = $(wildcard $(CORE)/include/*.h)
CFLAGS_BASE = -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -D_GNU_SOURCE \
	-I$(CORE)/include -I$(ENGINE_INCLUDE) -I$(BACKEND_INCLUDE)
CFLAGS ?= -O2 -g
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

driver: $(BUILD)/parity_driver $(BUILD)/parity_driver_san

$(BUILD)/parity_driver: $(HERE)driver.c $(HERE)net_commands.inc $(SOURCES) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) -o $@ $(HERE)driver.c $(SOURCES) -lm -lpthread

$(BUILD)/parity_driver_san: $(HERE)driver.c $(HERE)net_commands.inc $(SOURCES) $(HEADERS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) -O1 -g $(SAN) -o $@ $(HERE)driver.c $(SOURCES) -lm -lpthread

clean:
	rm -rf $(BUILD)

.PHONY: driver clean
