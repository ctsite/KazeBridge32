// SPDX-License-Identifier: GPL-3.0-or-later
//
// Topic rules with no ESP-IDF dependency, host-tested in
// test/host/test_mqtt_rules.c (docs/mqtt.md#topic-names).

#pragma once

#include <stdbool.h>
#include <stddef.h>

// The longest device topic. It is also the client ID and Home Assistant's
// node ID.
#define MQR_TOPIC_MAX 32
// The longest prefix 0.2 versions stored.
#define MQR_PREFIX_MAX 16

// 1 to max ASCII letters, digits, '_' or '-': what a topic level and a
// Home Assistant node ID both accept.
bool mqr_name_ok(const char *s, size_t max);

// The prefix 0.2 versions put before each unit's topic part: the stored
// one, or "kaze".
const char *mqr_prefix(const char *stored);

// The device topic: the stored one when valid, else <prefix>_<bridge ID>,
// which is also what 0.2 versions used for the bridge itself.
void mqr_topic(const char *stored, const char *prefix, const char *bridge_id, char *out, size_t len);

// Splits a command topic, cmnd/<device topic>/<unit>/<Command>. True when
// it belongs to this device topic, with the unit part copied into unit
// and *cmd pointing at the command name inside topic.
bool mqr_split_cmnd(const char *topic, const char *device, char *unit, size_t unit_len, const char **cmd);
