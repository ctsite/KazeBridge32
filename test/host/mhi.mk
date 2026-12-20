# SPDX-License-Identifier: GPL-3.0-or-later
MHI_SRC := $(ROOT)/components/kb_int_mhi/src
TESTS += test_mhi
test_mhi_SRCS := test_mhi.c $(MHI_SRC)/mhi_proto.c $(MHI_SRC)/mhi_tables.c
test_mhi_CFLAGS := -I$(MHI_SRC)
