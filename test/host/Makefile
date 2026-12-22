# SPDX-License-Identifier: GPL-3.0-or-later
#
# Host tests for the code that needs no hardware: protocol parsing and
# encoding, write merging, settings documents.
#
#   make -C test/host            build and run every test
#   make -C test/host test_kinds run one
#
# Each <area>.mk next to this file adds its tests:
#   TESTS += test_foo
#   test_foo_SRCS := test_foo.c ../../components/.../foo.c

CC ?= cc
ROOT := ../..
KB_SDK_DIR ?= $(HOME)/esp
KB_IDF_VERSION := $(shell sed -n 's/^KB_IDF_VERSION="\(.*\)"/\1/p' $(ROOT)/tools/sdk_versions.sh)
IDF_PATH ?= $(KB_SDK_DIR)/esp-idf-$(KB_IDF_VERSION)
# cJSON comes from the component manager (espressif/cjson) since ESP-IDF 6,
# so a firmware build fetches it; CI passes a copy of its own.
CJSON_DIR ?= $(ROOT)/managed_components/espressif__cjson/cJSON
BUILD := build

# ESP-IDF's AES (TF-PSA-Crypto's), for the tests that need kb_aes_cbc.
TFPSA := $(IDF_PATH)/components/mbedtls/mbedtls/tf-psa-crypto
CRYPTO_AES_SRCS := common/kb_crypto_host_aes.c $(TFPSA)/platform/platform_util.c \
                   $(addprefix $(TFPSA)/drivers/builtin/src/,aes.c aesce.c aesni.c)
CRYPTO_AES_CFLAGS := -I$(TFPSA)/include -I$(TFPSA)/drivers/builtin/include -I$(TFPSA)/drivers/builtin/src -I$(TFPSA)/core

CFLAGS := -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -g -O0 \
          -fsanitize=address,undefined -fno-omit-frame-pointer \
          -DKB_HOST_TEST=1 \
          -I$(ROOT)/components/kb_core/include -I$(CJSON_DIR) -Istub -Icommon

COMMON_SRCS := common/check.c $(CJSON_DIR)/cJSON.c $(ROOT)/components/kb_core/src/kb_kinds.c \
               $(ROOT)/components/kb_core/src/kb_crypto_util.c common/kb_crypto_host.c \
               $(ROOT)/components/kb_core/src/kb_webauth.c

TESTS :=
.DEFAULT_GOAL := all
include $(sort $(wildcard *.mk))

.PHONY: all clean $(TESTS)
all: $(addprefix $(BUILD)/,$(TESTS))
	@set -e; for t in $^; do echo "== $$t"; (cd $(ROOT)/test && $(CURDIR)/$$t); done

define TEST_template
$(BUILD)/$(1): $$($(1)_SRCS) $(COMMON_SRCS) $(wildcard common/*.h stub/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $$($(1)_CFLAGS) -o $$@ $$(filter %.c,$$^) -lm
$(1): $(BUILD)/$(1)
	cd $(ROOT)/test && $(CURDIR)/$(BUILD)/$(1)
endef
$(foreach t,$(TESTS),$(eval $(call TEST_template,$(t))))

clean:
	$(RM) -r $(BUILD)
