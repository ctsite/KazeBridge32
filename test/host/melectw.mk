# SPDX-License-Identifier: GPL-3.0-or-later
MELECTW_SRC := $(ROOT)/components/kb_int_melectw/src
TESTS += test_melectw
test_melectw_SRCS := test_melectw.c $(MELECTW_SRC)/melectw_proto.c
test_melectw_CFLAGS := -I$(MELECTW_SRC)
