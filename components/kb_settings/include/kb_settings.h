// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_settings: settings as JSON documents in NVS, one per area and one per
// unit, that survive both upgrades and downgrades
// (docs/architecture.md#compatibility-across-versions):
//
// - A version reads the keys it knows and ignores the rest.
// - When it saves, it changes only its own keys and writes every other key
//   back as it found it. So callers always load a document, edit the
//   parsed tree, and save that tree; never build a document from scratch
//   over an existing one.
// - Keys are only ever added. A missing key takes its default.
//
// Document keys (NVS keys, at most 15 characters, permanent):
//   net    Wi-Fi network              ui     UI language, time zone
//   setup  setup progress             admin  admin password hash
//   plat   platform and ID counters   mqtt   MQTT settings
//   uNN    one unit each (u00..)      a_<integration>  account sign-in
//   t_<integration>  account tokens (left out of backups)

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "kb_restarts.h"
#include "kb_settings_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t kb_settings_init(void);

// The parsed document, or NULL when it doesn't exist. Caller frees.
cJSON *kb_settings_load(const char *key);

// Like kb_settings_load, but an empty object when the document doesn't
// exist. NULL only when a stored document can't be parsed: the caller must
// then leave it alone rather than overwrite it.
cJSON *kb_settings_load_obj(const char *key);

esp_err_t kb_settings_save(const char *key, const cJSON *doc);
esp_err_t kb_settings_erase(const char *key);
// Changes whenever a document is saved or erased (restore and erase-all
// included). Read it before loading a document whose answer is cached,
// and load again once it differs.
uint32_t kb_settings_generation(void);
// Erase the whole nvs partition: every setting, the Wi-Fi driver's data,
// HomeKit pairings and Matter fabrics. fctry stays. Holds the settings
// lock afterwards, so nothing is written before the caller restarts.
esp_err_t kb_settings_erase_all(void);
bool kb_settings_exists(const char *key);

// Visit every stored document key starting with `prefix` ("" for all).
typedef void (*kb_settings_key_cb)(const char *key, void *ctx);
void kb_settings_foreach(const char *prefix, kb_settings_key_cb cb, void *ctx);

// Convenience for one field of one document.
bool kb_settings_get_str(const char *key, const char *field, char *out, size_t len);
esp_err_t kb_settings_set_str(const char *key, const char *field, const char *value); // NULL removes

// ---- Backup and restore (docs/settings-page.md#settings-backup) -------

// The backup file as JSON text (caller frees), secrets included, tokens
// (t_*) left out.
char *kb_settings_backup(const char *bridge_id, const char *firmware, int64_t now, size_t *len);

// Check a backup file. Returns ESP_ERR_INVALID_ARG when it isn't one.
// `summary` (caller frees) gets the fields of /api/restore/check.
esp_err_t kb_settings_restore_check(const char *text, size_t len, const char *my_bridge_id,
                                    const char *my_firmware, cJSON **summary);

// Replace every settings document with the backup's. The caller restarts.
esp_err_t kb_settings_restore(const char *text, size_t len);

// ---- System records (not settings: not in backups) ---------------------

// Incremented at every start by kb_settings_init().
uint32_t kb_sys_boot_count(void);

// Record why the firmware is about to restart itself, so the next start
// can tell an update from a crash. The chip reports every deliberate
// restart only as a software reset.
void kb_sys_set_restart_reason(const char *reason);

// The reason recorded before this start ("" when none), read once at init.
const char *kb_sys_recorded_restart_reason(void);

// Why this start happened: the recorded reason, else the chip's own
// (power_on, reset_button, restart, crash, watchdog, brownout, unknown).
const char *kb_sys_restart_reason(void);

// What the crash that caused this start left behind, or NULL.
#define KB_CRASH_TRACE 12
typedef struct {
    uint32_t pc;       // where it happened
    uint32_t uptime_s;
    uint8_t core;
    char task[16];     // the task that ran on that core
    char why[80];      // the exception, or the text of abort()
    uint32_t trace[KB_CRASH_TRACE]; // the callers, up to a 0 (Xtensa chips only)
} kb_crash_t;
const kb_crash_t *kb_sys_crash(void);
// Its trace as addresses separated by spaces, for addr2line; "" without one.
void kb_sys_crash_trace(char *out, size_t len);

// Restarts for low voltage (brownout) since the power was last connected;
// *last_at gets the start time of the last one, 0 while the clock wasn't
// known since it.
uint32_t kb_sys_brownouts(int64_t *last_at);

// Restarts of this image by cause since the counts were last cleared, this
// start included.
void kb_sys_restarts(kb_restarts_t *out);
void kb_sys_restarts_clear(void);

// The clock is set: keep the time of a low-voltage restart, if this start
// was one. Cheap to call more than once.
void kb_sys_clock_known(void);

// Small persistent values for the firmware's own bookkeeping (OTA
// self-test, previous version). Not settings: not in backups.
esp_err_t kb_sys_set_str(const char *key, const char *value);
bool kb_sys_get_str(const char *key, char *out, size_t len);

// ---- Factory data: pairing codes in the "fctry" partition --------------
// Kept through settings resets and restores; gone only when the flash is
// erased.

bool kb_fctry_get_str(const char *key, char *out, size_t len);
esp_err_t kb_fctry_set_str(const char *key, const char *value);

#ifdef __cplusplus
}
#endif
