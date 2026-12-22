# SPDX-License-Identifier: GPL-3.0-or-later
COMFORTCLOUD_SRC := $(ROOT)/components/kb_int_comfortcloud/src
TESTS += test_comfortcloud test_comfortcloud_auth
test_comfortcloud_SRCS := test_comfortcloud.c $(COMFORTCLOUD_SRC)/cc_proto.c $(COMFORTCLOUD_SRC)/cc_sched.c
test_comfortcloud_CFLAGS := -I$(COMFORTCLOUD_SRC)
test_comfortcloud_auth_SRCS := test_comfortcloud_auth.c $(COMFORTCLOUD_SRC)/cc_auth.c
test_comfortcloud_auth_CFLAGS := -I$(COMFORTCLOUD_SRC)
