# SPDX-License-Identifier: GPL-3.0-or-later
HITACHI_SRC := $(ROOT)/components/kb_int_hitachi/src
TESTS += test_hitachi
test_hitachi_SRCS := test_hitachi.c $(HITACHI_SRC)/hitachi_proto.c $(HITACHI_SRC)/hitachi_sigv4.c $(HITACHI_SRC)/hitachi_crypto.c
test_hitachi_CFLAGS := -I$(HITACHI_SRC)
