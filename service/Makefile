# Home+'s service, in C.
#   make              -> build/<linux or darwin>/homeplus-service, for this computer: a stand-in for the TV's luna bus
#                        (src/luna_mock.c), which tools/native-preview/harness.js speaks for. It's what the tests in
#                        ../test and the preview run. settings-pages beside it prints Settings' pages for them
#   make webos        -> build/webos/homeplus-service, for the TV: 32-bit ARM, its luna bus (src/luna_ls2.c), OpenSSL
#                        linked in; and homeplus-key, what the remote's keys run
#   make test         -> its own tests (test/*_test.c), on this computer; T="keys_test qr_test" runs those alone
#   make sanitize     -> the same tests under AddressSanitizer and UBSan: the first fault fails them
# It needs OpenSSL 3's and zlib's headers (Debian: libssl-dev zlib1g-dev; a Mac: Homebrew's openssl@3).
# -j runs things side by side. BUILD_DIR is where a build goes (two at once each need their own).

VERSION := $(shell sed -n 's/.*"version"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' ../native/appinfo.json | head -1)
ifeq ($(VERSION),)
  $(error no version in ../native/appinfo.json)
endif

CC ?= cc
AR ?= ar
# (a folder shared with Docker on a Mac has a build for each)
BUILD_DIR ?= build/$(shell uname -s | tr A-Z a-z)
SANITIZE ?= 0

# (64-bit sizes and inode numbers on the 32-bit TV too: without them stat() fails on some of an overlay's files)
CFLAGS_ALL := -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -D_REENTRANT \
              -D_FILE_OFFSET_BITS=64 -Isrc -I../native/third_party

ifeq ($(SANITIZE),1)
  OPT := -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined
  RUN_ENV := UBSAN_OPTIONS=print_stacktrace=1
else
  # (the TV build's guards, so the tests meet what they stop)
  OPT := -g -O2 -fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2
  RUN_ENV :=
endif

# This computer's OpenSSL 3: pkg-config's (Linux), else Homebrew's
comma := ,
ifeq ($(shell pkg-config --exists openssl 2>/dev/null && echo yes),yes)
  SSL_CFLAGS := $(shell pkg-config --cflags openssl)
  SSL_LIBS := $(shell pkg-config --libs openssl)
else
  SSL_DIR := $(firstword $(wildcard /opt/homebrew/opt/openssl@3 /usr/local/opt/openssl@3))
  SSL_CFLAGS := $(if $(SSL_DIR),-I$(SSL_DIR)/include)
  SSL_LIBS := $(if $(SSL_DIR),-L$(SSL_DIR)/lib -Wl$(comma)-rpath$(comma)$(SSL_DIR)/lib) -lssl -lcrypto
endif

HOST_CFLAGS := $(CFLAGS_ALL) $(OPT) $(SSL_CFLAGS)
HOST_LIBS = $(SSL_LIBS) -lz -lpthread -lm

# (its paths are asked for only when it's used: there's no such compiler on a Mac)
WEBOS_SDK ?= $(HOME)/toolchain/arm-webos-linux-gnueabi_sdk-buildroot
WEBOS_CC := $(WEBOS_SDK)/bin/arm-webos-linux-gnueabi-gcc
WEBOS_STRIP := $(WEBOS_SDK)/bin/arm-webos-linux-gnueabi-strip
WEBOS_SYSROOT = $(shell $(WEBOS_CC) -print-sysroot)
# (it's root's, and reads what servers send: an overrun stack stops it, and what the loader fills in is read-only)
WEBOS_CFLAGS = $(CFLAGS_ALL) -g -O2 -ffunction-sections -fdata-sections -fPIE -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
               -I$(WEBOS_SYSROOT)/usr/include/luna-service2 -I$(WEBOS_SYSROOT)/usr/include/glib-2.0 \
               -I$(WEBOS_SYSROOT)/usr/lib/glib-2.0/include
WEBOS_LIBS = -L$(WEBOS_SYSROOT)/usr/lib -pie -Wl,-z,relro,-z,now -Wl,--gc-sections -lluna-service2 -lglib-2.0 -lz \
             -Wl,-Bstatic -lssl -lcrypto -Wl,-Bdynamic -lpthread -ldl -lm -Wl,-rpath-link,$(WEBOS_SYSROOT)/usr/lib

# Everything but main.c is in a library the tests link; the version is compiled in, so a new one rebuilds it all
MODULES := $(filter-out main luna_ls2 luna_mock homeplus_key,$(basename $(notdir $(wildcard src/*.c)))) cJSON
HOST_OBJ := $(MODULES:%=$(BUILD_DIR)/obj/%.o) $(BUILD_DIR)/obj/luna_mock.o
WEBOS_OBJ := $(MODULES:%=build/webos/obj/%.o) build/webos/obj/luna_ls2.o build/webos/obj/main.o
LIB := $(BUILD_DIR)/libservice.a

T ?= $(sort $(basename $(notdir $(wildcard test/*_test.c))))
RUN := $(addprefix run-,$(T))

.PHONY: all test sanitize webos clean $(RUN)
.SECONDARY:

all: $(BUILD_DIR)/homeplus-service $(BUILD_DIR)/settings-pages $(BUILD_DIR)/homeplus-key

vpath %.c src ../native/third_party test

$(BUILD_DIR)/obj/%.o: %.c ../native/appinfo.json Makefile
	@mkdir -p $(@D)
	$(CC) $(HOST_CFLAGS) -DHOMEPLUS_VERSION='"$(VERSION)"' -MMD -MP -c $< -o $@

$(LIB): $(HOST_OBJ)
	@rm -f $@
	@$(AR) rcs $@ $^

$(BUILD_DIR)/homeplus-service: $(BUILD_DIR)/obj/main.o $(LIB)
	$(CC) $(OPT) -o $@ $^ $(HOST_LIBS)

$(BUILD_DIR)/homeplus-key: $(BUILD_DIR)/obj/homeplus_key.o
	$(CC) $(OPT) -o $@ $^

$(BUILD_DIR)/settings-pages: $(BUILD_DIR)/obj/settings_pages.o $(LIB)
	$(CC) $(OPT) -o $@ $^ $(HOST_LIBS)

$(BUILD_DIR)/%_test: $(BUILD_DIR)/obj/%_test.o $(LIB)
	$(CC) $(OPT) -o $@ $^ $(HOST_LIBS)

# A test that hangs is stopped after two minutes (there's no `timeout` on a Mac). What a passing one prints stays in
# its .log
test: $(RUN)
	@echo "$(words $(RUN)) of the service's tests passed"

$(RUN): run-%: $(BUILD_DIR)/%
	@$(RUN_ENV) perl -e 'alarm shift; exec @ARGV or die' 120 $< > $<.log 2>&1 \
	  && echo "ok   $*" || { cat $<.log; echo "FAIL $*"; exit 1; }

sanitize:
	@$(MAKE) test SANITIZE=1 BUILD_DIR=$(BUILD_DIR)-sanitize

webos: build/webos/homeplus-service build/webos/homeplus-key

build/webos/obj/%.o: %.c ../native/appinfo.json Makefile
	@mkdir -p $(@D)
	$(WEBOS_CC) $(WEBOS_CFLAGS) -DHOMEPLUS_VERSION='"$(VERSION)"' -MMD -MP -c $< -o $@

# (.debug says where a crash in the log was: arm-webos-linux-gnueabi-addr2line -fe build/webos/homeplus-service.debug 0x...)
build/webos/homeplus-service: $(WEBOS_OBJ)
	$(WEBOS_CC) -o $@.debug $^ $(WEBOS_LIBS)
	$(WEBOS_STRIP) -o $@ $@.debug

build/webos/homeplus-key: build/webos/obj/homeplus_key.o
	$(WEBOS_CC) -o $@ $^ -pie -s -Wl,-z,relro,-z,now -Wl,--gc-sections

clean:
	rm -rf build

-include $(HOST_OBJ:.o=.d) $(BUILD_DIR)/obj/main.d $(BUILD_DIR)/obj/homeplus_key.d $(BUILD_DIR)/obj/settings_pages.d $(T:%=$(BUILD_DIR)/obj/%.d) $(WEBOS_OBJ:.o=.d)
