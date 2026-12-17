// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_platform.h"

#include <string.h>

#include "esp_log.h"
#include "kb_settings.h"

#define MAX_PLATFORMS 2

static const kb_platform_t *s_platforms[MAX_PLATFORMS];
static int s_count;
static const kb_platform_t *s_active;
static char s_chosen[12];
static bool s_loaded;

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

const char *kb_platform_chosen(void)
{
    if (!s_loaded) {
        s_loaded = true;
        kb_settings_get_str("plat", "platform", s_chosen, sizeof(s_chosen));
    }
    if (s_chosen[0]) {
        return s_chosen;
    }
    return s_count == 1 ? s_platforms[0]->id : NULL;
}

bool kb_platform_stored(void)
{
    kb_platform_chosen();
    return s_chosen[0] != '\0';
}

esp_err_t kb_platform_choose(const char *id)
{
    if (id && !kb_platform_find(id)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = kb_settings_set_str("plat", "platform", id ? id : "");
    if (err == ESP_OK) {
        strlcpy(s_chosen, id ? id : "", sizeof(s_chosen));
        s_loaded = true;
    }
    return err;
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
