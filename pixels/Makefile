# PAM Desktop pixels (portable C11): host build and tests.
#   make            static library build/libpam_desktop_pixels.a
#   make test       unit tests + the parity corpus digest (tests/parity.digest)
#   make asan       the same tests under AddressSanitizer + UBSan + LSan (build-asan/)
BUILD ?= build
CC ?= cc
AR ?= ar
OPT ?= -O3
SANITIZE ?=
# -ffp-contract=off: no FMA contraction, every float operation rounds like Rust.
CFLAGS_BASE = -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wdouble-promotion -Wconversion \
	-ffp-contract=off -fno-fast-math -fPIC -Iinclude
CFLAGS_ALL = $(CFLAGS_BASE) $(OPT) $(SANITIZE) $(CFLAGS)
LDFLAGS_ALL = $(SANITIZE) $(LDFLAGS) -lm

LIBRARY = $(BUILD)/libpam_desktop_pixels.a

all: $(LIBRARY)

$(BUILD)/pixels.o: src/pixels.c include/pam_desktop_pixels.h | $(BUILD)
	$(CC) $(CFLAGS_ALL) -c $< -o $@

$(LIBRARY): $(BUILD)/pixels.o
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/pixels_test: tests/pixels_test.c $(LIBRARY)
	$(CC) $(CFLAGS_ALL) $< $(LIBRARY) -o $@ $(LDFLAGS_ALL)

$(BUILD):
	mkdir -p $@

test: $(BUILD)/pixels_test
	$(BUILD)/pixels_test tests/parity.digest

asan:
	$(MAKE) BUILD=build-asan OPT=-O1 \
		SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer" test

clean:
	rm -rf build build-asan

.PHONY: all test asan clean
