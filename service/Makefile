# Home+ native C service.
#   make                                  -> build/host/homeplus-service (host + mock Luna)
#   make webos                            -> build/webos/homeplus-service (32-bit ARM, real LS2 + static OpenSSL)
#   make webos-foundation                 -> cross-compile foundation + luna_ls2 objects for ARM32 verification
#   make test                             -> build & run all service C unit tests
#   make sanitize                         -> run all service C unit tests under ASan + UBSan
#   make run-test TEST=<name> [SANITIZE=1] [BUILD_DIR=build/t-<x>] [EXTRA_SRC="..."]

VERSION := $(shell sed -n 's/.*"version"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' ../native/appinfo.json | head -1)
ifeq ($(VERSION),)
  VERSION := 0.0.0
endif

CC ?= cc
BUILD_DIR ?= build/host
SANITIZE ?= 0

COMMON_CFLAGS := -std=gnu11 -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
                 -D_REENTRANT -Isrc -I../native/third_party -DHOMEPLUS_VERSION=\"$(VERSION)\"

ifeq ($(SANITIZE),1)
  SAN_FLAGS := -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined
  RUN_ENV := UBSAN_OPTIONS=print_stacktrace=1
else
  SAN_FLAGS :=
  RUN_ENV :=
endif

# Host OpenSSL 3 detection (Linux pkg-config, macOS Homebrew arm64/x86_64, fallback)
UNAME_S := $(shell uname -s)
ifneq ($(shell pkg-config --exists openssl 2>/dev/null && echo yes),)
  HOST_SSL_CFLAGS := $(shell pkg-config --cflags openssl)
  HOST_SSL_LIBS   := $(shell pkg-config --libs openssl)
else ifneq ($(wildcard /opt/homebrew/opt/openssl@3/include/openssl/ssl.h),)
  HOST_SSL_CFLAGS := -I/opt/homebrew/opt/openssl@3/include
  HOST_SSL_LIBS   := -L/opt/homebrew/opt/openssl@3/lib -Wl,-rpath,/opt/homebrew/opt/openssl@3/lib -lssl -lcrypto
else ifneq ($(wildcard /usr/local/opt/openssl@3/include/openssl/ssl.h),)
  HOST_SSL_CFLAGS := -I/usr/local/opt/openssl@3/include
  HOST_SSL_LIBS   := -L/usr/local/opt/openssl@3/lib -Wl,-rpath,/usr/local/opt/openssl@3/lib -lssl -lcrypto
else
  HOST_SSL_CFLAGS :=
  HOST_SSL_LIBS   := -lssl -lcrypto
endif

HOST_CFLAGS := $(COMMON_CFLAGS) $(HOST_SSL_CFLAGS) $(SAN_FLAGS)
HOST_LIBS   := $(HOST_SSL_LIBS) -lz -lpthread -lm

# webOS 32-bit ARM toolchain (lazy '=' so macOS/host builds never invoke WEBOS_CC)
WEBOS_SDK ?= $(HOME)/toolchain/arm-webos-linux-gnueabi_sdk-buildroot
WEBOS_CC := $(WEBOS_SDK)/bin/arm-webos-linux-gnueabi-gcc
WEBOS_STRIP := $(WEBOS_SDK)/bin/arm-webos-linux-gnueabi-strip
WEBOS_SYSROOT = $(shell $(WEBOS_CC) -print-sysroot)
WEBOS_CFLAGS = $(COMMON_CFLAGS) -ffunction-sections -fdata-sections \
               -I$(WEBOS_SYSROOT)/usr/include/luna-service2 \
               -I$(WEBOS_SYSROOT)/usr/include/glib-2.0 \
               -I$(WEBOS_SYSROOT)/usr/lib/glib-2.0/include
WEBOS_LIBS = -L$(WEBOS_SYSROOT)/usr/lib -Wl,--gc-sections \
             -lluna-service2 -lglib-2.0 -lz \
             -Wl,-Bstatic -lssl -lcrypto -Wl,-Bdynamic \
             -lpthread -ldl -lm -Wl,-rpath-link,$(WEBOS_SYSROOT)/usr/lib

FOUNDATION_SRC := src/util.c src/loop.c src/work.c src/callers.c src/lang.c
HOST_LUNA_SRC  := src/luna_mock.c
WEBOS_LUNA_SRC := src/luna_ls2.c
CJSON_OBJ      := $(BUILD_DIR)/cJSON.o

# Per-test source lists (override or extend with EXTRA_SRC="src/foo.c ...")
TEST_SRCS_util_test      := $(FOUNDATION_SRC)
TEST_SRCS_loop_test      := $(FOUNDATION_SRC)
TEST_SRCS_luna_mock_test := $(FOUNDATION_SRC) $(HOST_LUNA_SRC)
TEST_SRCS_lang_test      := $(FOUNDATION_SRC)
TEST_SRCS_http_test      := src/http_server.c src/http_client.c $(FOUNDATION_SRC)

FOUNDATION_TESTS := util_test loop_test luna_mock_test lang_test

# Default source set for a test target if not explicitly listed above
TEST_SRC_LIST = $(if $(TEST_SRCS_$(TEST)),$(TEST_SRCS_$(TEST)),$(FOUNDATION_SRC) $(HOST_LUNA_SRC)) $(EXTRA_SRC)

.PHONY: all test sanitize run-test webos-foundation webos clean

all:
	@if [ -f src/main.c ]; then \
	  $(MAKE) $(BUILD_DIR)/homeplus-service; \
	else \
	  $(MAKE) test; \
	fi

$(CJSON_OBJ): ../native/third_party/cJSON.c ../native/third_party/cJSON.h
	@mkdir -p $(@D)
	$(CC) $(HOST_CFLAGS) -Wno-deprecated-declarations -c $< -o $@

$(BUILD_DIR)/homeplus-service: $(wildcard src/*.c) $(wildcard src/*.h) $(CJSON_OBJ)
	@mkdir -p $(@D)
	$(CC) $(HOST_CFLAGS) -o $@ $(filter-out src/luna_ls2.c,$(wildcard src/*.c)) $(CJSON_OBJ) $(HOST_LIBS)

run-test: $(CJSON_OBJ)
	@if [ -z "$(TEST)" ]; then echo "Usage: make run-test TEST=<name>" >&2; exit 2; fi
	@mkdir -p $(BUILD_DIR)
	$(CC) $(HOST_CFLAGS) -o $(BUILD_DIR)/$(TEST) test/$(TEST).c $(TEST_SRC_LIST) $(CJSON_OBJ) $(HOST_LIBS)
	$(RUN_ENV) $(BUILD_DIR)/$(TEST) $(TEST_ARGS)

test:
	@set -e; for t in $(FOUNDATION_TESTS); do \
	  $(MAKE) run-test TEST=$$t BUILD_DIR=$(BUILD_DIR) SANITIZE=$(SANITIZE); \
	done

sanitize:
	@$(MAKE) test BUILD_DIR=build/sanitize SANITIZE=1

WEBOS_FOUNDATION_SRCS := $(FOUNDATION_SRC) $(WEBOS_LUNA_SRC) ../native/third_party/cJSON.c

webos-foundation:
	@mkdir -p build/webos/obj
	@set -e; for src in $(WEBOS_FOUNDATION_SRCS); do \
	  obj="build/webos/obj/$$(basename $$src .c).o"; \
	  echo "  ARM-CC $$src"; \
	  $(WEBOS_CC) $(WEBOS_CFLAGS) -c $$src -o $$obj; \
	done
	@echo "webos-foundation: ok"

webos: build/webos/homeplus-service

build/webos/homeplus-service: $(wildcard src/*.c) $(wildcard src/*.h) ../native/third_party/cJSON.c
	@mkdir -p $(@D)
	$(WEBOS_CC) $(WEBOS_CFLAGS) -o $@ $(filter-out src/luna_mock.c,$(wildcard src/*.c)) ../native/third_party/cJSON.c $(WEBOS_LIBS)
	$(WEBOS_STRIP) $@

clean:
	rm -rf build
