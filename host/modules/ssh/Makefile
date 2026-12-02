# The ssh module of the pam-desktop host: libssh2 + mbedTLS + Monocypher and
# the module itself, as one static library, plus its tests.
#
#   make            libpam_ssh.a (release flags)
#   make test       unit tests (no network)
#   make SAN=1 ...  the same under ASan + UBSan + LSan
#
# Build directory: $(BUILD) (default build/; out of tree with BUILD=/path).

BUILD ?= build
CC ?= cc
SAN ?=
JOBS ?= 4

ROOT := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
V := $(ROOT)vendor

ifeq ($(SAN),1)
  SANFLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined
  OPT := -O1 -g
else
  SANFLAGS :=
  OPT := -O2 -g
endif

COMMON := $(OPT) $(SANFLAGS) -fPIC -D_GNU_SOURCE
MBED_CFLAGS := $(COMMON) -std=c99 -I$(V)/mbedtls/include -I$(V)/mbedtls/library
MONO_CFLAGS := $(COMMON) -std=c99 -I$(V)/monocypher
SSH2_CFLAGS := $(COMMON) -std=c99 -DHAVE_CONFIG_H -DLIBSSH2_MBEDTLS -DLIBSSH2_LIBRARY \
  -I$(ROOT)config -I$(V)/libssh2/include -I$(V)/libssh2/src -I$(V)/mbedtls/include -I$(V)/monocypher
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

$(OBJ)/mbedtls/%.o: $(V)/mbedtls/library/%.c
	@mkdir -p $(dir $@)
	$(CC) $(MBED_CFLAGS) -c $< -o $@
$(OBJ)/libssh2/%.o: $(V)/libssh2/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(SSH2_CFLAGS) -c $< -o $@
$(OBJ)/monocypher/%.o: $(V)/monocypher/%.c
	@mkdir -p $(dir $@)
	$(CC) $(MONO_CFLAGS) -c $< -o $@
$(OBJ)/pam/%.o: $(ROOT)src/%.c $(wildcard $(ROOT)src/*.h $(ROOT)include/*.h $(ROOT)assumed/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(PAM_CFLAGS) -c $< -o $@
$(OBJ)/standin/%.o: $(ROOT)standin/%.c $(wildcard $(ROOT)assumed/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(PAM_CFLAGS) -c $< -o $@

$(VENDOR_LIB): $(MBED_OBJ) $(SSH2_OBJ) $(MONO_OBJ)
	rm -f $@ && ar rcs $@ $^
$(LIB): $(PAM_OBJ)
	rm -f $@ && ar rcs $@ $^
$(STANDIN_LIB): $(STANDIN_OBJ)
	rm -f $@ && ar rcs $@ $^

LINK := $(LIB) $(STANDIN_LIB) $(VENDOR_LIB) -lpthread

$(BUILD)/test_ssh: $(ROOT)tests/test_ssh.c $(LIB) $(STANDIN_LIB) $(VENDOR_LIB)
	$(CC) $(PAM_CFLAGS) -I$(ROOT)standin $< -o $@ $(LINK)
$(BUILD)/ssh_parity_driver: $(ROOT)tests/ssh_parity_driver.c $(LIB) $(STANDIN_LIB) $(VENDOR_LIB)
	$(CC) $(PAM_CFLAGS) -I$(ROOT)standin $< -o $@ $(LINK)

$(BUILD)/argon2_helper: $(ROOT)tests/argon2_helper.c $(V)/monocypher/monocypher.c
	$(CC) -O2 -I$(V)/monocypher $^ -o $@

test: $(BUILD)/test_ssh $(BUILD)/ssh_parity_driver $(BUILD)/argon2_helper
	$(BUILD)/test_ssh

clean:
	rm -rf $(BUILD)
