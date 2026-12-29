// SPDX-License-Identifier: GPL-3.0-or-later
//
// The storage-independent part of kb_settings: field helpers that edit a
// parsed document in place (so unknown keys survive), and the settings
// backup format. No ESP-IDF headers here, so the host tests build it.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KB_BACKUP_MAGIC "kazebridge32_backup"
#define KB_BACKUP_FORMAT 1

// Field access with defaults. A field of the wrong type counts as missing.
const char *kb_json_str(const cJSON *obj, const char *name, const char *def);
double kb_json_num(const cJSON *obj, const char *name, double def);
bool kb_json_bool(const cJSON *obj, const char *name, bool def);
cJSON *kb_json_obj(cJSON *obj, const char *name); // the child object, created when missing

// Replace a field or add it, keeping the order and every other field.
// kb_json_set_str with NULL removes the field.
void kb_json_set_str(cJSON *obj, const char *name, const char *value);
void kb_json_set_num(cJSON *obj, const char *name, double value);
void kb_json_set_bool(cJSON *obj, const char *name, bool value);
void kb_json_set_null(cJSON *obj, const char *name);
void kb_json_set_item(cJSON *obj, const char *name, cJSON *item); // takes ownership

// Compare dotted versions ("0.4.1"): <0, 0, >0. Pre-release suffixes after
// '-' sort before the release and among themselves as semantic versioning
// orders them ("0.5.0-beta.2" < "0.5.0-beta.10" < "0.5.0").
int kb_version_compare(const char *a, const char *b);

// Whether a document key may be stored and restored: 1..15 characters of
// [A-Za-z0-9_].
bool kb_settings_key_valid(const char *key);

// Whether a UI language code may be stored (ui.lang): a language tag of at
// most 15 characters, 2-3 lowercase letters then "-" subtags of 1-8 letters
// or digits ("en", "zh-Hant", "pt-BR"). Only the form is checked: the
// languages themselves are data of the web page (i18n/languages.json), so a
// new one needs no firmware change, and a page that doesn't know a stored
// code follows the browser instead.
#define KB_LANG_MAX 15
bool kb_settings_lang_valid(const char *code);

// A key is a unit slot ("u00".."u99").
bool kb_settings_is_unit_key(const char *key);

// Build a backup. `docs` maps document keys to their stored text; keys
// starting with "t_" are left out, and so are the devices that stay signed
// in ("stay" in "admin"). A stored text that isn't valid JSON is
// kept verbatim under "raw". Takes no ownership of `docs`.
cJSON *kb_backup_build(const char *bridge_id, const char *firmware, int64_t now, const cJSON *docs_text);

// Parse and validate a backup file. NULL when it isn't one. A backup made
// by a version that didn't know "stay" in "admin" loses it here.
cJSON *kb_backup_parse(const char *text, size_t len);

// What a backup holds, as /api/restore/check reports it.
cJSON *kb_backup_summary(const cJSON *backup, const char *my_bridge_id, const char *my_firmware);

#ifdef __cplusplus
}
#endif
