// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_web_stay.h"

#include <string.h>

#include "kb_settings_doc.h"

static int nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool parse(const char *hex, uint8_t out[32])
{
    if (strlen(hex) != 64) {
        return false;
    }
    for (int i = 0; i < 32; i++) {
        int a = nibble(hex[2 * i]), b = nibble(hex[2 * i + 1]);
        if (a < 0 || b < 0) {
            return false;
        }
        out[i] = (uint8_t)(a << 4 | b);
    }
    return true;
}

void stay_read(const cJSON *admin, stay_t *out)
{
    memset(out, 0, sizeof(*out));
    const cJSON *stay = cJSON_GetObjectItemCaseSensitive(admin, "stay");
    const char *salt = kb_json_str(admin, "salt", "");
    if (!salt[0] || !kb_json_str(admin, "hash", "")[0] || strcmp(kb_json_str(stay, "of", ""), salt) != 0) {
        return;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(stay, "h"))
    {
        if (out->n < STAY_MAX && cJSON_IsString(it) && parse(it->valuestring, out->h[out->n])) {
            out->n++;
        }
    }
}

bool stay_has(const stay_t *s, const uint8_t h[32])
{
    for (int i = 0; i < s->n; i++) {
        if (memcmp(s->h[i], h, 32) == 0) {
            return true;
        }
    }
    return false;
}

static bool write(cJSON *admin, const stay_t *s)
{
    static const char hex[] = "0123456789abcdef";
    cJSON *stay = cJSON_CreateObject();
    cJSON *list = cJSON_AddArrayToObject(stay, "h");
    bool ok = list && cJSON_AddStringToObject(stay, "of", kb_json_str(admin, "salt", ""));
    for (int i = 0; ok && i < s->n; i++) {
        char text[65];
        for (int j = 0; j < 32; j++) {
            text[2 * j] = hex[s->h[i][j] >> 4];
            text[2 * j + 1] = hex[s->h[i][j] & 15];
        }
        text[64] = '\0';
        cJSON *it = cJSON_CreateString(text);
        ok = it && cJSON_AddItemToArray(list, it);
    }
    if (!ok) {
        cJSON_Delete(stay);
        return false;
    }
    stay_clear(admin);
    if (!cJSON_AddItemToObject(admin, "stay", stay)) {
        cJSON_Delete(stay);
        return false;
    }
    return true;
}

bool stay_add(cJSON *admin, const uint8_t h[32])
{
    if (!kb_json_str(admin, "salt", "")[0] || !kb_json_str(admin, "hash", "")[0]) {
        return false;
    }
    stay_t s;
    stay_read(admin, &s);
    if (s.n == STAY_MAX) {
        memmove(s.h, s.h + 1, sizeof(s.h[0]) * (STAY_MAX - 1));
        s.n--;
    }
    memcpy(s.h[s.n++], h, 32);
    return write(admin, &s);
}

bool stay_drop(cJSON *admin, const uint8_t h[32])
{
    stay_t s;
    stay_read(admin, &s);
    for (int i = 0; i < s.n; i++) {
        if (memcmp(s.h[i], h, 32) == 0) {
            memmove(s.h + i, s.h + i + 1, sizeof(s.h[0]) * (size_t)(s.n - i - 1));
            s.n--;
            return s.n ? write(admin, &s) : stay_clear(admin);
        }
    }
    return false;
}

bool stay_clear(cJSON *admin)
{
    if (!cJSON_GetObjectItemCaseSensitive(admin, "stay")) {
        return false;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(admin, "stay");
    return true;
}
