# SPDX-License-Identifier: GPL-3.0-or-later
TESTS += test_settings
test_settings_SRCS := test_settings.c $(ROOT)/components/kb_settings/src/kb_settings_doc.c
test_settings_CFLAGS := -I$(ROOT)/components/kb_settings/include
