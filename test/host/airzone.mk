# SPDX-License-Identifier: GPL-3.0-or-later
AZ_SRC := $(ROOT)/components/kb_int_airzone/src
TESTS += test_airzone
test_airzone_SRCS := test_airzone.c $(AZ_SRC)/az_proto.c
test_airzone_CFLAGS := -I$(AZ_SRC)
