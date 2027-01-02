# SPDX-License-Identifier: GPL-3.0-or-later
MIHOME_DIR := $(ROOT)/components/kb_int_mihome
MIHOME_GEN := $(BUILD)/mihome
TESTS += test_mihome
test_mihome_SRCS := test_mihome.c $(MIHOME_DIR)/src/xm_proto.c $(MIHOME_DIR)/src/xm_spec.c $(CRYPTO_AES_SRCS) \
                    $(MIHOME_GEN)/xm_vocab.h
test_mihome_CFLAGS := -I$(MIHOME_DIR)/src -I$(MIHOME_GEN) $(CRYPTO_AES_CFLAGS)

# The words as the firmware builds them.
$(MIHOME_GEN)/xm_vocab.h: $(MIHOME_DIR)/vocab/vocab.json $(MIHOME_DIR)/vocab/vocab.py
	@mkdir -p $(MIHOME_GEN)
	python3 -B $(MIHOME_DIR)/vocab/vocab.py $< --out $@

# A unit, with the real driver and xm_lan.c over a made-up device; and the
# account, with the real xm_cloud.c over a made-up service.
TESTS += test_mihome_unit test_mihome_cloud
MIHOME_PARSE := $(filter-out test_mihome.c,$(test_mihome_SRCS))
MIHOME_STUBS := -DCONFIG_KB_INT_MIHOME_MAX_DEVICES=32 -DCONFIG_KB_INT_MIHOME_SESSION_STACK=8192 \
                -Istub_mihome -Istub_panasonic -I$(MIHOME_DIR)/include
test_mihome_unit_SRCS := test_mihome_unit.c $(MIHOME_DIR)/src/kb_int_mihome.c $(MIHOME_PARSE)
test_mihome_unit_CFLAGS := $(MIHOME_STUBS) $(test_mihome_CFLAGS)
test_mihome_cloud_SRCS := test_mihome_cloud.c $(MIHOME_PARSE)
test_mihome_cloud_CFLAGS := $(MIHOME_STUBS) $(test_mihome_CFLAGS)
