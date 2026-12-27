# SPDX-License-Identifier: GPL-3.0-or-later
SKYPORTHOME_SRC := $(ROOT)/components/kb_int_skyporthome/src
TESTS += test_skyporthome
test_skyporthome_SRCS := test_skyporthome.c $(SKYPORTHOME_SRC)/skyporthome_proto.c
test_skyporthome_CFLAGS := -I$(SKYPORTHOME_SRC)
