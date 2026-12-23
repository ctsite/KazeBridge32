# SPDX-License-Identifier: GPL-3.0-or-later
EL_SRC := $(ROOT)/components/kb_int_echonet/src
TESTS += test_echonet
test_echonet_SRCS := test_echonet.c $(EL_SRC)/el_proto.c
test_echonet_CFLAGS := -I$(EL_SRC)
