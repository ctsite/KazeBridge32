# SPDX-License-Identifier: GPL-3.0-or-later
DYSON_SRC := $(ROOT)/components/kb_int_dyson/src
TESTS += test_dyson
test_dyson_SRCS := test_dyson.c $(DYSON_SRC)/dyson_proto.c
test_dyson_CFLAGS := -I$(DYSON_SRC)
