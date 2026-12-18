# SPDX-License-Identifier: GPL-3.0-or-later
TESTS += test_mqtt_rules
test_mqtt_rules_SRCS := test_mqtt_rules.c $(ROOT)/components/kb_mqtt/src/kb_mqtt_rules.c
test_mqtt_rules_CFLAGS := -I$(ROOT)/components/kb_mqtt/src
