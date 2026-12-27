# SPDX-License-Identifier: GPL-3.0-or-later
ONECTA_SRC := $(ROOT)/components/kb_int_onecta/src
TESTS += test_onecta
test_onecta_SRCS := test_onecta.c $(ONECTA_SRC)/onecta_proto.c
test_onecta_CFLAGS := -I$(ONECTA_SRC)
