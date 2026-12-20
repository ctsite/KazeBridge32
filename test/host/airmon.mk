# SPDX-License-Identifier: GPL-3.0-or-later
AIRMON_SRC := $(ROOT)/components/kb_int_airmon/src
TESTS += test_airmon
test_airmon_SRCS := test_airmon.c $(AIRMON_SRC)/airmon_proto.c
test_airmon_CFLAGS := -I$(AIRMON_SRC)
