// SPDX-License-Identifier: GPL-3.0-or-later
//
// The smart-home platforms (HomeKit, Matter). Exactly one runs: the one
// chosen in settings, read at boot. main registers the platforms the image
// carries; the web UI and others reach them only through this interface.

#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char code[24];       // HomeKit "XXX-XX-XXX", or the Matter manual code "XXXX-XXX-XXXX"
    char setup_uri[48];  // "X-HM://…" or "MT:…"
    bool factory;        // the codes come from the factory data
    bool paired;
    int controllers;     // HomeKit controllers or Matter fabrics
} kb_pairing_t;

typedef struct {
    const char *id;      // "homekit", "matter"
    esp_err_t (*start)(void);
    esp_err_t (*pairing)(kb_pairing_t *out);
    int (*controllers)(void);
} kb_platform_t;

esp_err_t kb_platform_register(const kb_platform_t *platform);
int kb_platform_count(void);
const kb_platform_t *kb_platform_get(int index);
const kb_platform_t *kb_platform_find(const char *id);

// The choice stored in settings, or NULL before one is made.
const char *kb_platform_chosen(void);
esp_err_t kb_platform_choose(const char *id);

// Start the chosen platform; does nothing when one already runs.
esp_err_t kb_platform_start(void);
const kb_platform_t *kb_platform_active(void);

#ifdef __cplusplus
}
#endif
