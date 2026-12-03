# PAM Desktop host runtime (portable C11), stage 7 of docs/rustless-plan.md.
#   make            static library build/libpam_desktop_host.a and build/pam-desktop-host
#   make test       unit and module tests (build/*_test)
#   make asan       the same tests under AddressSanitizer + UBSan (build-asan/)
#   make glibc      the newest glibc symbol the host binary needs (must be <= 2.35)
#   make windows    the portable part and its tests for Windows (mingw-w64,
#                   build-windows/); run them with `make windows-test` (Wine)
BUILD ?= build
CC ?= cc
AR ?= ar
OPT ?= -O2
SANITIZE ?=
CFLAGS_BASE = -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -Wshadow -Wno-unused-parameter \
	-ffp-contract=off -fno-fast-math -fPIC -Iinclude -Isrc -Ivendor/ryu -Ivendor/monocypher -Ivendor/bearssl/inc
CFLAGS_ALL = $(CFLAGS_BASE) $(OPT) $(SANITIZE) $(CFLAGS)
# Vendored code keeps its own warnings to itself.
CFLAGS_VENDOR = -std=c11 -D_DEFAULT_SOURCE -w -ffp-contract=off -fno-fast-math -fPIC -Ivendor/ryu \
	-Ivendor/monocypher -Ivendor/bearssl/inc -Ivendor/bearssl/src -Ivendor/sqlite $(OPT) $(SANITIZE) $(CFLAGS)
# The flags libsqlite3-sys 0.36 (`bundled`) compiles SQLite with.
SQLITE_FLAGS = -DSQLITE_CORE -DSQLITE_DEFAULT_FOREIGN_KEYS=1 -DSQLITE_ENABLE_API_ARMOR \
	-DSQLITE_ENABLE_COLUMN_METADATA -DSQLITE_ENABLE_DBSTAT_VTAB -DSQLITE_ENABLE_FTS3 \
	-DSQLITE_ENABLE_FTS3_PARENTHESIS -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_JSON1 \
	-DSQLITE_ENABLE_LOAD_EXTENSION=1 -DSQLITE_ENABLE_MEMORY_MANAGEMENT -DSQLITE_ENABLE_RTREE \
	-DSQLITE_ENABLE_STAT4 -DSQLITE_SOUNDEX -DSQLITE_THREADSAFE=1 -DSQLITE_USE_URI -DHAVE_USLEEP=1 \
	-DHAVE_ISNAN -D_POSIX_THREAD_SAFE_FUNCTIONS
LDLIBS = -lz -ldl -lm -lpthread
LDFLAGS_ALL = $(SANITIZE) $(LDFLAGS)

SOURCES = $(sort $(filter-out src/main.c,$(wildcard src/*.c)))
OBJECTS = $(SOURCES:src/%.c=$(BUILD)/obj/%.o)
BEARSSL = aes_ct64 aes_ct64_enc aes_ct64_ctr ghash_ctmul64 gcm ccopy dec32le enc32le dec32be enc32be
VENDOR_OBJECTS = $(BEARSSL:%=$(BUILD)/vendor/bearssl_%.o) $(BUILD)/vendor/sqlite3.o \
	$(BUILD)/vendor/monocypher-ed25519.o
LIBRARY = $(BUILD)/libpam_desktop_host.a
TESTS = $(patsubst tests/%.c,$(BUILD)/%,$(wildcard tests/*_test.c))

all: $(LIBRARY) $(BUILD)/pam-desktop-host

$(BUILD)/obj/%.o: src/%.c $(wildcard src/*.h src/*.inc include/*.h) | $(BUILD)/obj
	$(CC) $(CFLAGS_ALL) -c $< -o $@

# Files that include vendored sources build with the vendor flags.
$(BUILD)/obj/ryu_d2d.o: src/ryu_d2d.c | $(BUILD)/obj
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@
$(BUILD)/obj/ed25519.o: src/ed25519.c src/ed25519.h | $(BUILD)/obj
	$(CC) $(CFLAGS_VENDOR) -Isrc -c $< -o $@
$(BUILD)/obj/aes_gcm.o: src/aes_gcm.c src/aes_gcm.h | $(BUILD)/obj
	$(CC) $(CFLAGS_VENDOR) -Isrc -c $< -o $@

$(BUILD)/vendor/bearssl_%.o: vendor/bearssl/src/%.c | $(BUILD)/vendor
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@
$(BUILD)/vendor/sqlite3.o: vendor/sqlite/sqlite3.c | $(BUILD)/vendor
	$(CC) $(CFLAGS_VENDOR) $(SQLITE_FLAGS) -c $< -o $@
$(BUILD)/vendor/monocypher-ed25519.o: vendor/monocypher/monocypher-ed25519.c | $(BUILD)/vendor
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@

$(LIBRARY): $(OBJECTS) $(VENDOR_OBJECTS)
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/pam-desktop-host: src/main.c $(LIBRARY)
	$(CC) $(CFLAGS_ALL) $< $(LIBRARY) -o $@ $(LDFLAGS_ALL) $(LDLIBS)

$(BUILD)/%_test: tests/%_test.c tests/test.h $(LIBRARY)
	$(CC) $(CFLAGS_ALL) -Itests $< $(LIBRARY) -o $@ $(LDFLAGS_ALL) $(LDLIBS)

# The C side of the fixture recorder (rust-recorder/ is the Rust side).
$(BUILD)/recorder: tests/recorder.c $(LIBRARY)
	$(CC) $(CFLAGS_ALL) -Itests $< $(LIBRARY) -o $@ $(LDFLAGS_ALL) $(LDLIBS)

$(BUILD)/obj $(BUILD)/vendor:
	mkdir -p $@

test: $(TESTS) $(BUILD)/recorder
	@set -e; for t in $(TESTS); do echo "== $$t"; ./$$t; done

asan:
	$(MAKE) BUILD=build-asan OPT="-O1 -g" SANITIZE="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined" test

glibc: $(BUILD)/pam-desktop-host
	@objdump -T $< | grep -o 'GLIBC_[0-9.]*' | sort -t. -k1,1 -k2,2n -k3,3n -u | tail -1

clean:
	rm -rf build build-asan

.PHONY: all test asan glibc clean windows windows-test

# Windows (mingw-w64, cross): the sources that need no POSIX socket,
# process or zlib API yet, and the tests of them. tests/windows-build.sh
# runs this in a container and the tests under Wine.
WINDOWS_CC ?= x86_64-w64-mingw32-gcc
WINDOWS_AR ?= x86_64-w64-mingw32-ar
WINDOWS_SOURCES = util json json_struct ryu_d2d manifest pe windows_php console
WINDOWS_TESTS = json_test windows_test
WINDOWS_FLAGS = -D__USE_MINGW_ANSI_STDIO=1 -D_WIN32_WINNT=0x0601 -static
WINDOWS_LIBS = -lws2_32 -lcrypt32 -lbcrypt -lpthread

windows:
	$(MAKE) BUILD=build-windows CC=$(WINDOWS_CC) AR=$(WINDOWS_AR) \
		CFLAGS="$(WINDOWS_FLAGS)" LDFLAGS="-static" LDLIBS="$(WINDOWS_LIBS)" \
		SOURCES="$(WINDOWS_SOURCES:%=src/%.c)" VENDOR_OBJECTS= \
		$(WINDOWS_TESTS:%=build-windows/%)

windows-test:
	@set -e; for t in $(WINDOWS_TESTS); do echo "== $$t.exe (wine)"; wine build-windows/$$t.exe; done

