// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_settings_doc.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const char *kb_json_str(const cJSON *obj, const char *name, const char *def)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsString(it) && it->valuestring ? it->valuestring : def;
}

double kb_json_num(const cJSON *obj, const char *name, double def)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsNumber(it) ? it->valuedouble : def;
}

bool kb_json_bool(const cJSON *obj, const char *name, bool def)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsBool(it) ? cJSON_IsTrue(it) : def;
}

cJSON *kb_json_obj(cJSON *obj, const char *name)
{
    cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, name);
    if (cJSON_IsObject(it)) {
        return it;
    }
    cJSON *fresh = cJSON_CreateObject();
    kb_json_set_item(obj, name, fresh);
    return fresh;
}

void kb_json_set_item(cJSON *obj, const char *name, cJSON *item)
{
    if (!obj || !item) {
        cJSON_Delete(item);
        return;
    }
    if (cJSON_GetObjectItemCaseSensitive(obj, name)) {
        cJSON_ReplaceItemInObjectCaseSensitive(obj, name, item);
    } else {
        cJSON_AddItemToObject(obj, name, item);
    }
}

void kb_json_set_str(cJSON *obj, const char *name, const char *value)
{
    if (!value) {
        cJSON_DeleteItemFromObjectCaseSensitive(obj, name);
        return;
    }
    kb_json_set_item(obj, name, cJSON_CreateString(value));
}

void kb_json_set_num(cJSON *obj, const char *name, double value)
{
    kb_json_set_item(obj, name, cJSON_CreateNumber(value));
}

void kb_json_set_bool(cJSON *obj, const char *name, bool value)
{
    kb_json_set_item(obj, name, cJSON_CreateBool(value));
}

void kb_json_set_null(cJSON *obj, const char *name)
{
    kb_json_set_item(obj, name, cJSON_CreateNull());
}

int kb_version_compare(const char *a, const char *b)
{
    if (!a || !b) {
        return a ? 1 : (b ? -1 : 0);
    }
    while (*a || *b) {
        if (*a == '-' || *b == '-' || !*a || !*b) {
            break;
        }
        long x = strtol(a, (char **)&a, 10);
        long y = strtol(b, (char **)&b, 10);
        if (x != y) {
            return x < y ? -1 : 1;
        }
        if (*a == '.') {
            a++;
        }
        if (*b == '.') {
            b++;
        }
    }
    // Numeric parts equal so far: more parts wins, a pre-release loses.
    bool a_pre = *a == '-', b_pre = *b == '-';
    if (*a && !a_pre && !*b) {
        return 1;
    }
    if (*b && !b_pre && !*a) {
        return -1;
    }
    if (a_pre != b_pre) {
        return a_pre ? -1 : 1;
    }
    return strcmp(a, b) < 0 ? -1 : (strcmp(a, b) > 0 ? 1 : 0);
}

bool kb_settings_key_valid(const char *key)
{
    size_t n = key ? strlen(key) : 0;
    if (n == 0 || n > 15) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        if (!isalnum((unsigned char)key[i]) && key[i] != '_') {
            return false;
        }
    }
    return true;
}

bool kb_settings_lang_valid(const char *code)
{
    size_t n = code ? strlen(code) : 0;
    if (n < 2 || n > KB_LANG_MAX) {
        return false;
    }
    size_t i = 0;
    while (i < n && code[i] >= 'a' && code[i] <= 'z') {
        i++;
    }
    if (i < 2 || i > 3) {
        return false;
    }
    while (i < n) {
        if (code[i++] != '-') {
            return false;
        }
        size_t start = i;
        while (i < n && isalnum((unsigned char)code[i])) {
            i++;
        }
        if (i - start < 1 || i - start > 8) {
            return false;
        }
    }
    return true;
}

bool kb_settings_is_unit_key(const char *key)
{
    return key && key[0] == 'u' && isdigit((unsigned char)key[1]) && isdigit((unsigned char)key[2]) &&
           key[3] == '\0';
}

cJSON *kb_backup_build(const char *bridge_id, const char *firmware, int64_t now, const cJSON *docs_text)
{
    cJSON *b = cJSON_CreateObject();
    cJSON_AddNumberToObject(b, KB_BACKUP_MAGIC, KB_BACKUP_FORMAT);
    cJSON_AddStringToObject(b, "bridge_id", bridge_id ? bridge_id : "");
    cJSON_AddStringToObject(b, "firmware", firmware ? firmware : "");
    if (now > 0) {
        cJSON_AddNumberToObject(b, "created_at", (double)now);
    } else {
        cJSON_AddNullToObject(b, "created_at");
    }
    cJSON *docs = cJSON_AddObjectToObject(b, "docs");
    cJSON *raw = NULL;
    const cJSON *it;
    cJSON_ArrayForEach(it, docs_text)
    {
        if (!it->string || strncmp(it->string, "t_", 2) == 0 || !cJSON_IsString(it)) {
            continue;
        }
        cJSON *parsed = cJSON_Parse(it->valuestring);
        if (parsed) {
            cJSON_AddItemToObject(docs, it->string, parsed);
        } else {
            if (!raw) {
                raw = cJSON_AddObjectToObject(b, "raw");
            }
            cJSON_AddStringToObject(raw, it->string, it->valuestring);
        }
    }
    return b;
}

cJSON *kb_backup_parse(const char *text, size_t len)
{
    if (!text || len == 0) {
        return NULL;
    }
    cJSON *b = cJSON_ParseWithLength(text, len);
    if (!cJSON_IsObject(b)) {
        cJSON_Delete(b);
        return NULL;
    }
    const cJSON *magic = cJSON_GetObjectItemCaseSensitive(b, KB_BACKUP_MAGIC);
    const cJSON *docs = cJSON_GetObjectItemCaseSensitive(b, "docs");
    if (!cJSON_IsNumber(magic) || magic->valueint < 1 || !cJSON_IsObject(docs)) {
        cJSON_Delete(b);
        return NULL;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, docs)
    {
        if (!kb_settings_key_valid(it->string) || !cJSON_IsObject(it)) {
            cJSON_Delete(b);
            return NULL;
        }
    }
    const cJSON *raw = cJSON_GetObjectItemCaseSensitive(b, "raw");
    cJSON_ArrayForEach(it, raw)
    {
        if (!kb_settings_key_valid(it->string) || !cJSON_IsString(it)) {
            cJSON_Delete(b);
            return NULL;
        }
    }
    return b;
}

cJSON *kb_backup_summary(const cJSON *backup, const char *my_bridge_id, const char *my_firmware)
{
    cJSON *s = cJSON_CreateObject();
    const char *id = kb_json_str(backup, "bridge_id", "");
    const char *fw = kb_json_str(backup, "firmware", "");
    cJSON_AddStringToObject(s, "bridge_id", id);
    cJSON_AddStringToObject(s, "firmware", fw);
    const cJSON *created = cJSON_GetObjectItemCaseSensitive(backup, "created_at");
    if (cJSON_IsNumber(created)) {
        cJSON_AddNumberToObject(s, "created_at", created->valuedouble);
    } else {
        cJSON_AddNullToObject(s, "created_at");
    }
    const cJSON *docs = cJSON_GetObjectItemCaseSensitive(backup, "docs");
    const char *ssid = kb_json_str(cJSON_GetObjectItemCaseSensitive(docs, "net"), "ssid", NULL);
    if (ssid) {
        cJSON_AddStringToObject(s, "network", ssid);
    } else {
        cJSON_AddNullToObject(s, "network");
    }
    int units = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, docs)
    {
        if (kb_settings_is_unit_key(it->string)) {
            units++;
        }
    }
    cJSON_AddNumberToObject(s, "units", units);
    cJSON_AddBoolToObject(s, "same_bridge", my_bridge_id && strcasecmp(id, my_bridge_id) == 0);
    cJSON_AddBoolToObject(s, "newer", my_firmware && kb_version_compare(fw, my_firmware) > 0);
    return s;
}
