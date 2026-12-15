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
IDF_PATH ?= $(HOME)/esp/esp-idf-v5.5.5
CJSON_DIR := $(IDF_PATH)/components/json/cJSON
BUILD := build

CFLAGS := -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations -g -O0 \
          -fsanitize=address,undefined -fno-omit-frame-pointer \
          -DKB_HOST_TEST=1 \
          -I$(ROOT)/components/kb_core/include -I$(CJSON_DIR) -Istub -Icommon

COMMON_SRCS := common/check.c $(CJSON_DIR)/cJSON.c $(ROOT)/components/kb_core/src/kb_kinds.c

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
