# SPDX-License-Identifier: GPL-3.0-or-later
# Host tests of kb_int_daikin's parsing and encoding code.

DAIKIN_SRC := $(ROOT)/components/kb_int_daikin/src

TESTS += test_daikin_kv test_daikin_disc test_daikin_dsiot test_daikin_brp069 test_daikin_skyfi

test_daikin_kv_SRCS := test_daikin_kv.c $(DAIKIN_SRC)/daikin_kv.c $(DAIKIN_SRC)/daikin_json.c
test_daikin_kv_CFLAGS := -I$(DAIKIN_SRC)

test_daikin_disc_SRCS := test_daikin_disc.c $(DAIKIN_SRC)/daikin_disc.c $(DAIKIN_SRC)/daikin_kv.c
test_daikin_disc_CFLAGS := -I$(DAIKIN_SRC)

test_daikin_dsiot_SRCS := test_daikin_dsiot.c $(DAIKIN_SRC)/daikin_dsiot_codec.c $(DAIKIN_SRC)/daikin_json.c
test_daikin_dsiot_CFLAGS := -I$(DAIKIN_SRC)

test_daikin_brp069_SRCS := test_daikin_brp069.c $(DAIKIN_SRC)/daikin_brp069_codec.c $(DAIKIN_SRC)/daikin_kv.c
test_daikin_brp069_CFLAGS := -I$(DAIKIN_SRC)

test_daikin_skyfi_SRCS := test_daikin_skyfi.c $(DAIKIN_SRC)/daikin_skyfi_codec.c $(DAIKIN_SRC)/daikin_kv.c
test_daikin_skyfi_CFLAGS := -I$(DAIKIN_SRC)
