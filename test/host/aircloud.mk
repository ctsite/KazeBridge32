# SPDX-License-Identifier: GPL-3.0-or-later
AIRCLOUD_SRC := $(ROOT)/components/kb_int_aircloud/src
TESTS += test_aircloud
test_aircloud_SRCS := test_aircloud.c $(AIRCLOUD_SRC)/aircloud_proto.c
test_aircloud_CFLAGS := -I$(AIRCLOUD_SRC)
