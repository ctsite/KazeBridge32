# SPDX-License-Identifier: GPL-3.0-or-later
KUMO_SRC := $(ROOT)/components/kb_int_kumo/src
TESTS += test_kumo
test_kumo_SRCS := test_kumo.c $(KUMO_SRC)/kumo_proto.c $(KUMO_SRC)/kumo_model.c
test_kumo_CFLAGS := -I$(KUMO_SRC)
TESTS += test_kumo_tree
test_kumo_tree_SRCS := test_kumo_tree.c $(KUMO_SRC)/kumo_tree.c $(KUMO_SRC)/kumo_proto.c
test_kumo_tree_CFLAGS := -I$(KUMO_SRC)
