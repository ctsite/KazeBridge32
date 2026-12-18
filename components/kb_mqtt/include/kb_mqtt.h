// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_mqtt: optional MQTT client with Tasmota-style topics and Home
// Assistant discovery (docs/mqtt.md).

#pragma once

#include <stddef.h>

#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KB_MQTT_OFF = 0,
    KB_MQTT_CONNECTING,
    KB_MQTT_CONNECTED,
    KB_MQTT_ERROR,
} kb_mqtt_state_t;

// Reads the settings and connects when MQTT is enabled.
esp_err_t kb_mqtt_start(void);

kb_mqtt_state_t kb_mqtt_state(void);
const char *kb_mqtt_state_name(kb_mqtt_state_t s);
const char *kb_mqtt_error(void); // stable code, or NULL

// GET /api/mqtt.
cJSON *kb_mqtt_config_json(void);
// PUT /api/mqtt: saves and reconnects. On a bad field, err gets the code.
esp_err_t kb_mqtt_config_put(const cJSON *body, char *err, size_t err_len);
// services.mqtt in /api/bridge.
cJSON *kb_mqtt_info_json(void);
// The device topic every topic starts from: the one set on the MQTT tab,
// or the default (docs/mqtt.md#topic-names).
void kb_mqtt_topic(char *out, size_t len);

typedef void (*kb_mqtt_listener_t)(void *ctx);
void kb_mqtt_set_listener(kb_mqtt_listener_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
