# SPDX-License-Identifier: GPL-3.0-or-later
TESTS += test_usage
test_usage_SRCS := test_usage.c $(ROOT)/components/kb_usage/src/kb_usage_report.c \
                   $(ROOT)/components/kb_settings/src/kb_restarts.c
test_usage_CFLAGS := -I$(ROOT)/components/kb_usage/src -I$(ROOT)/components/kb_settings/include

# The choice itself, with the real kb_usage.c over a made-up bridge.
TESTS += test_usage_choice
test_usage_choice_SRCS := test_usage_choice.c $(ROOT)/components/kb_usage/src/kb_usage_report.c \
                          $(ROOT)/components/kb_settings/src/kb_restarts.c
test_usage_choice_CFLAGS := -Istub_usage -I$(ROOT)/components/kb_usage/src -I$(ROOT)/components/kb_usage/include \
                            -I$(ROOT)/components/kb_settings/include -I$(ROOT)/components/kb_ota/include \
                            -I$(ROOT)/components/kb_net/include -I$(ROOT)/components/kb_mqtt/include
