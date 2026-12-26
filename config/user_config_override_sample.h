// SPDX-License-Identifier: GPL-3.0-or-later
//
// Copy this file to config/user_config_override.h (git ignores that name)
// and keep only the lines you need. Every option you change must be
// #undef'd first. The options and their meaning are in user_config.h;
// `python3 tools/kb_config.py show` prints what the next build will use.
//
// The examples below are commented out; remove the // in front of a pair
// to use it.

// A Daikin-only build, smaller and without cloud code:
//
// #undef  KB_INT_PANASONIC
// #define KB_INT_PANASONIC 0
// #undef  KB_INT_HITACHI
// #define KB_INT_HITACHI 0

// HomeKit only, no Matter, on an 8 MB board:
//
// #undef  KB_MATTER
// #define KB_MATTER 0

// Fewer web UI languages: list language codes from i18n/languages.json,
// separated by spaces. The first one is also the fallback here.
//
// #undef  KB_UI_LANGUAGES
// #define KB_UI_LANGUAGES "<code> <code>"

// Updates from your own server, with its own CA certificate in config/:
//
// #undef  KB_OTA_URL
// #define KB_OTA_URL "https://updates.example.net/kazebridge32/latest.json"
// #undef  KB_OTA_BETA_URL
// #define KB_OTA_BETA_URL "https://updates.example.net/kazebridge32/beta.json"
// #undef  KB_OTA_CA_FILE
// #define KB_OTA_CA_FILE "my_ca.pem"

// Sign the images with a key of your own. Custom builds don't need one: it
// is for forks that replace the public keys in config/certs/ too.
//
// #undef  KB_SIGNING_KEY
// #define KB_SIGNING_KEY "/path/to/my_signing_key.pem"

// Usage statistics to a relay of your own (relay/usage/), or "" for none
// at all: then the settings page never asks.
//
// #undef  KB_USAGE_URL
// #define KB_USAGE_URL "https://usage.example.net/usage/v1"

// Skip the setup hotspot: join this network on first boot.
//
// #undef  KB_WIFI_SSID
// #define KB_WIFI_SSID "my network"
// #undef  KB_WIFI_PASSWORD
// #define KB_WIFI_PASSWORD "my password"

// Start with MQTT on, against a broker with a self-signed certificate:
//
// #undef  KB_MQTT_HOST
// #define KB_MQTT_HOST "broker.lan"
// #undef  KB_MQTT_TLS
// #define KB_MQTT_TLS 1
// #undef  KB_MQTT_CA_FILE
// #define KB_MQTT_CA_FILE "broker_ca.pem"

// A password on the setup hotspot:
//
// #undef  KB_HOTSPOT_PASSWORD
// #define KB_HOTSPOT_PASSWORD "at least 8 characters"
