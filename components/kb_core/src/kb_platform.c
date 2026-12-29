// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_platform.h"

#include <string.h>

#include "esp_log.h"
#include "kb_settings.h"

#define MAX_PLATFORMS 2

static const kb_platform_t *s_platforms[MAX_PLATFORMS];
static int s_count;
static const kb_platform_t *s_active;
static char s_chosen[12]; // `platform`: the platform chosen last, also while off
static char s_off[12];    // `off`: the platform it was turned off from
static bool s_loaded;

static void load(void)
{
    if (!s_loaded) {
        s_loaded = true;
        kb_settings_get_str("plat", "platform", s_chosen, sizeof(s_chosen));
        kb_settings_get_str("plat", "off", s_off, sizeof(s_off));
    }
}

// Saves one field and keeps the copy here in step with what is stored.
static esp_err_t store(const char *field, char *copy, const char *value)
{
    if (strcmp(copy, value) == 0) {
        return ESP_OK;
    }
    esp_err_t err = kb_settings_set_str("plat", field, value[0] ? value : NULL);
    if (err == ESP_OK) {
        strlcpy(copy, value, sizeof(s_chosen));
    }
    return err;
}

esp_err_t kb_platform_register(const kb_platform_t *platform)
{
    if (!platform || s_count >= MAX_PLATFORMS) {
        return ESP_ERR_INVALID_ARG;
    }
    s_platforms[s_count++] = platform;
    return ESP_OK;
}

int kb_platform_count(void)
{
    return s_count;
}

const kb_platform_t *kb_platform_get(int index)
{
    return index >= 0 && index < s_count ? s_platforms[index] : NULL;
}

const kb_platform_t *kb_platform_find(const char *id)
{
    for (int i = 0; id && i < s_count; i++) {
        if (strcmp(s_platforms[i]->id, id) == 0) {
            return s_platforms[i];
        }
    }
    return NULL;
}

// `off` counts only while it names the platform chosen last. A version
// that doesn't know it starts that platform; when somebody chooses the
// other one there, that choice holds here too.
bool kb_platform_off(void)
{
    load();
    return s_off[0] && strcmp(s_off, s_chosen) == 0;
}

const char *kb_platform_chosen(void)
{
    if (kb_platform_off()) {
        return NULL;
    }
    if (s_chosen[0]) {
        return s_chosen;
    }
    return s_count == 1 ? s_platforms[0]->id : NULL;
}

const char *kb_platform_choice(void)
{
    return kb_platform_off() ? KB_PLATFORM_OFF : kb_platform_chosen();
}

bool kb_platform_stored(void)
{
    load();
    return s_chosen[0] != '\0';
}

// Two fields, saved one after the other: whichever way it goes, a power
// cut in between leaves a platform chosen, never a choice that can't be read.
esp_err_t kb_platform_choose(const char *id)
{
    load();
    esp_err_t err;
    if (id && strcmp(id, KB_PLATFORM_OFF) == 0) {
        // An older version needs a platform to start, or its page has none
        // to show and no way to choose one.
        err = s_chosen[0] || !s_count ? ESP_OK : store("platform", s_chosen, s_platforms[0]->id);
        return err == ESP_OK ? store("off", s_off, s_chosen) : err;
    }
    if (id && !kb_platform_find(id)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    err = store("off", s_off, "");
    return err == ESP_OK ? store("platform", s_chosen, id ? id : "") : err;
}

esp_err_t kb_platform_start(void)
{
    if (s_active) {
        return ESP_OK;
    }
    const kb_platform_t *p = kb_platform_find(kb_platform_chosen());
    if (!p) {
        if (kb_platform_chosen()) {
            ESP_LOGW("boot", "Platform %s is not in this image", kb_platform_chosen());
        }
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = p->start();
    if (err == ESP_OK) {
        s_active = p;
    }
    return err;
}

const kb_platform_t *kb_platform_active(void)
{
    return s_active;
}
