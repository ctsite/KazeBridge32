# SPDX-License-Identifier: GPL-3.0-or-later
TESTS += test_usage
test_usage_SRCS := test_usage.c $(ROOT)/components/kb_usage/src/kb_usage_report.c \
                   $(ROOT)/components/kb_settings/src/kb_restarts.c
test_usage_CFLAGS := -I$(ROOT)/components/kb_usage/src -I$(ROOT)/components/kb_settings/include
