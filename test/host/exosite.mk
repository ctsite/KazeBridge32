# SPDX-License-Identifier: GPL-3.0-or-later
EXOSITE_SRC := $(ROOT)/components/kb_int_exosite/src
TESTS += test_exosite
test_exosite_SRCS := test_exosite.c $(EXOSITE_SRC)/exosite_proto.c
test_exosite_CFLAGS := -I$(EXOSITE_SRC)
