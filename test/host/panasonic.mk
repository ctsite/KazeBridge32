# SPDX-License-Identifier: GPL-3.0-or-later
PANASONIC_SRC := $(ROOT)/components/kb_int_panasonic/src
TESTS += test_panasonic
test_panasonic_SRCS := test_panasonic.c $(PANASONIC_SRC)/pn_jscan.c $(PANASONIC_SRC)/pn_profile.c \
                       $(PANASONIC_SRC)/pn_kind.c $(PANASONIC_SRC)/pn_taiseia.c $(PANASONIC_SRC)/pn_lan_parse.c \
                       $(PANASONIC_SRC)/pn_cloud_parse.c
test_panasonic_CFLAGS := -I$(PANASONIC_SRC)
