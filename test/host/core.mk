# SPDX-License-Identifier: GPL-3.0-or-later
# Signing in to an account on its service's own page, with kb_core's real
# code for it and a made-up integration.
TESTS += test_account_link
test_account_link_SRCS := test_account_link.c $(ROOT)/components/kb_core/src/kb_account_link.c \
                          $(ROOT)/components/kb_settings/src/kb_settings_doc.c
test_account_link_CFLAGS := -DCONFIG_KB_MAX_UNITS=4 -Istub_link -Istub_panasonic -I$(ROOT)/components/kb_core/src \
                            -I$(ROOT)/components/kb_settings/include
# What a search finds while the account or its region changes.
TESTS += test_discovery
test_discovery_SRCS := test_discovery.c $(ROOT)/components/kb_core/src/kb_discovery.c \
                       $(ROOT)/components/kb_core/src/kb_identity.c $(ROOT)/components/kb_settings/src/kb_settings_doc.c
test_discovery_CFLAGS := -DCONFIG_KB_MAX_UNITS=4 -Wno-unused-variable -Istub_discovery -Istub_link -Istub_panasonic \
                         -I$(ROOT)/components/kb_core/src -I$(ROOT)/components/kb_settings/include
