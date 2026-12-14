# The ssh module of the pam-desktop host: libssh2 + mbedTLS + Monocypher and
# the module itself, as one static library, plus its tests.
#
#   make            libpam_ssh.a (release flags)
#   make test       unit tests (no network)
#   make SAN=1 ...  the same under ASan + UBSan + LSan
#   make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar ...
#                   Windows (MinGW-w64, static winpthreads); tests/wine.sh
#                   builds and runs the unit tests under Wine in Docker
#
# Build directory: $(BUILD) (default build/; out of tree with BUILD=/path).

BUILD ?= build
CC ?= cc
SAN ?=
JOBS ?= 4

ROOT := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
V := $(ROOT)vendor

WINDOWS := $(if $(findstring mingw,$(CC)),1,)
EXE := $(if $(WINDOWS),.exe,)

ifeq ($(SAN),1)
  SANFLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined
  OPT := -O1 -g
else
  SANFLAGS :=
  OPT := -O3 -g
endif

# Mbed TLS with thread safety (mbedtls-config/pam_mbedtls_config.h): in every
# unit that includes one of its headers, since it changes their layout.
MBED_USER := -I$(ROOT)mbedtls-config -DMBEDTLS_USER_CONFIG_FILE=\"pam_mbedtls_config.h\"
# What every such object is built from besides its source: an incremental
# build that kept objects from before a change here would mix layouts.
MBED_DEPS := $(ROOT)mbedtls-config/pam_mbedtls_config.h $(ROOT)Makefile \
  $(wildcard $(V)/mbedtls/include/mbedtls/*.h $(V)/mbedtls/include/psa/*.h)

ifeq ($(WINDOWS),1)
  # libssh2's hand-crafted Windows configuration (libssh2_setup.h)
  COMMON := $(OPT) -D_GNU_SOURCE -D_WIN32_WINNT=0x0601 $(MBED_USER)
  SSH2_CONFIG :=
  SYSLIBS := -static -lws2_32 -lbcrypt -lpthread
else
  COMMON := $(OPT) $(SANFLAGS) -fPIC -D_GNU_SOURCE $(MBED_USER)
  SSH2_CONFIG := -DHAVE_CONFIG_H -I$(ROOT)config
  SYSLIBS := -lpthread
endif
MBED_CFLAGS := $(COMMON) -std=c99 -I$(V)/mbedtls/include -I$(V)/mbedtls/library
MONO_CFLAGS := $(COMMON) -std=c99 -I$(V)/monocypher
SSH2_CFLAGS := $(COMMON) -std=c99 $(SSH2_CONFIG) -DLIBSSH2_MBEDTLS -DLIBSSH2_LIBRARY \
  -I$(V)/libssh2/include -I$(V)/libssh2/src -I$(V)/mbedtls/include -I$(V)/monocypher
PAM_CFLAGS := $(COMMON) -std=c11 -Wall -Wextra -Wshadow -Wno-unused-parameter \
  -I$(ROOT)include -I$(ROOT)assumed -I$(ROOT)src -I$(V)/libssh2/include \
  -I$(V)/mbedtls/include -I$(V)/monocypher

MBED_SRC := $(filter-out $(V)/mbedtls/library/ssl% $(V)/mbedtls/library/x509% \
  $(V)/mbedtls/library/net_sockets.c $(V)/mbedtls/library/debug.c \
  $(V)/mbedtls/library/mps%,$(wildcard $(V)/mbedtls/library/*.c))
SSH2_SRC := $(filter-out $(V)/libssh2/src/agent_win.c,$(wildcard $(V)/libssh2/src/*.c))
MONO_SRC := $(V)/monocypher/monocypher.c $(V)/monocypher/monocypher-ed25519.c
PAM_SRC := $(wildcard $(ROOT)src/*.c)
STANDIN_SRC := $(wildcard $(ROOT)standin/*.c)

OBJ := $(BUILD)/obj
MBED_OBJ := $(patsubst $(V)/mbedtls/library/%.c,$(OBJ)/mbedtls/%.o,$(MBED_SRC))
SSH2_OBJ := $(patsubst $(V)/libssh2/src/%.c,$(OBJ)/libssh2/%.o,$(SSH2_SRC))
MONO_OBJ := $(patsubst $(V)/monocypher/%.c,$(OBJ)/monocypher/%.o,$(MONO_SRC))
PAM_OBJ := $(patsubst $(ROOT)src/%.c,$(OBJ)/pam/%.o,$(PAM_SRC))
STANDIN_OBJ := $(patsubst $(ROOT)standin/%.c,$(OBJ)/standin/%.o,$(STANDIN_SRC))

LIB := $(BUILD)/libpam_ssh.a
VENDOR_LIB := $(BUILD)/libpam_ssh_vendor.a
STANDIN_LIB := $(BUILD)/libpam_ssh_standin.a

.PHONY: all test clean vendor
all: $(LIB) $(VENDOR_LIB)
vendor: $(VENDOR_LIB)

$(OBJ)/mbedtls/%.o: $(V)/mbedtls/library/%.c $(MBED_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(MBED_CFLAGS) -c $< -o $@
$(OBJ)/libssh2/%.o: $(V)/libssh2/src/%.c $(MBED_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(SSH2_CFLAGS) -c $< -o $@
$(OBJ)/monocypher/%.o: $(V)/monocypher/%.c
	@mkdir -p $(dir $@)
	$(CC) $(MONO_CFLAGS) -c $< -o $@
$(OBJ)/pam/%.o: $(ROOT)src/%.c $(wildcard $(ROOT)src/*.h $(ROOT)include/*.h $(ROOT)assumed/*.h) $(MBED_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(PAM_CFLAGS) -c $< -o $@
$(OBJ)/standin/%.o: $(ROOT)standin/%.c $(wildcard $(ROOT)assumed/*.h) $(MBED_DEPS)
	@mkdir -p $(dir $@)
	$(CC) $(PAM_CFLAGS) -c $< -o $@

$(VENDOR_LIB): $(MBED_OBJ) $(SSH2_OBJ) $(MONO_OBJ)
	rm -f $@ && $(AR) rcs $@ $^
$(LIB): $(PAM_OBJ)
	rm -f $@ && $(AR) rcs $@ $^
$(STANDIN_LIB): $(STANDIN_OBJ)
	rm -f $@ && $(AR) rcs $@ $^

LINK := $(LIB) $(STANDIN_LIB) $(VENDOR_LIB) $(SYSLIBS)

$(BUILD)/test_ssh$(EXE): $(ROOT)tests/test_ssh.c $(LIB) $(STANDIN_LIB) $(VENDOR_LIB) $(MBED_DEPS)
	$(CC) $(PAM_CFLAGS) -I$(ROOT)standin $< -o $@ $(LINK)
$(BUILD)/ssh_parity_driver$(EXE): $(ROOT)tests/ssh_parity_driver.c $(LIB) $(STANDIN_LIB) $(VENDOR_LIB) $(MBED_DEPS)
	$(CC) $(PAM_CFLAGS) -I$(ROOT)standin $< -o $@ $(LINK)

# libssh2's packet reader against crafted server bytes (vendor/PATCHES,
# security fixes); built like the libssh2 sources, with its private headers
$(BUILD)/test_libssh2_hardening$(EXE): $(ROOT)tests/test_libssh2_hardening.c $(VENDOR_LIB) $(MBED_DEPS)
	$(CC) $(filter-out -DLIBSSH2_LIBRARY,$(SSH2_CFLAGS)) -Wall -Wextra $< -o $@ $(VENDOR_LIB) $(SYSLIBS)

$(BUILD)/argon2_helper$(EXE): $(ROOT)tests/argon2_helper.c $(V)/monocypher/monocypher.c
	$(CC) -O2 -I$(V)/monocypher $^ -o $@

test: $(BUILD)/test_ssh$(EXE) $(BUILD)/test_libssh2_hardening$(EXE) $(BUILD)/ssh_parity_driver$(EXE) $(BUILD)/argon2_helper$(EXE)
	$(BUILD)/test_libssh2_hardening$(EXE)
	$(BUILD)/test_ssh$(EXE)

clean:
	rm -rf $(BUILD)
