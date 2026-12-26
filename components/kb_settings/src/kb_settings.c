// SPDX-License-Identifier: GPL-3.0-or-later
//
// Settings documents in NVS. Each document is one blob of JSON text in the
// "kb" namespace. NVS writes a new blob completely before it drops the old
// one, so a power cut during a save leaves the previous document intact.

#include "kb_settings.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "soc/soc.h"

#define NS_SETTINGS "kb"
#define NS_SYS "kb_sys"
#define K_RESTARTS "restarts"
#define MAX_DOC (32 * 1024)

static const char *TAG = "boot";
static SemaphoreHandle_t s_lock;
static uint32_t s_boot_count;
// Restarts for low voltage since the power was last connected, and when
// the last one happened (0 until the clock is known).
static uint32_t s_brownouts;
static int64_t s_brownout_at;
static bool s_brownout_pending; // this start was one, its time not yet kept
static char s_recorded_reason[24];
static kb_restarts_t s_restarts;
// Counts writes to the settings namespace, so readers can cache a
// document's answer until any document changes.
static volatile uint32_t s_generation;

static char *read_text(const char *key, size_t *out_len)
{
    nvs_handle_t h;
    if (nvs_open(NS_SETTINGS, NVS_READONLY, &h) != ESP_OK) {
        return NULL;
    }
    size_t len = 0;
    char *text = NULL;
    if (nvs_get_blob(h, key, NULL, &len) == ESP_OK && len > 0 && len <= MAX_DOC) {
        text = malloc(len + 1);
        if (text && nvs_get_blob(h, key, text, &len) == ESP_OK) {
            text[len] = '\0';
            if (out_len) {
                *out_len = len;
            }
        } else {
            free(text);
            text = NULL;
        }
    }
    nvs_close(h);
    return text;
}

static esp_err_t write_text(const char *key, const char *text, size_t len)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS_SETTINGS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(h, key, text, len);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    // After the write: a reader that saw the new count reads the new text.
    s_generation++;
    return err;
}

uint32_t kb_settings_generation(void)
{
    return s_generation;
}

void kb_crash_init(void); // kb_crash.c

// The code of this image, and the chip's ROM.
static bool in_code(uint32_t a)
{
    extern const char _text_start[], _text_end[], _iram_text_start[], _iram_text_end[];
    return (a >= (uintptr_t)_text_start && a < (uintptr_t)_text_end) ||
           (a >= (uintptr_t)_iram_text_start && a < (uintptr_t)_iram_text_end) ||
           (a >= SOC_IROM_MASK_LOW && a < SOC_IROM_MASK_HIGH);
}

static void count_restart(nvs_handle_t h)
{
    size_t size = sizeof(s_restarts);
    if (nvs_get_blob(h, K_RESTARTS, &s_restarts, &size) != ESP_OK || size != sizeof(s_restarts)) {
        memset(&s_restarts, 0, sizeof(s_restarts));
    }
    // The build's own hash: two builds may have the same version.
    uint32_t image;
    memcpy(&image, esp_app_get_description()->app_elf_sha256, sizeof(image));
    const kb_crash_t *crash = kb_sys_crash();
    uint32_t at[KB_CRASH_AT];
    if (crash) {
        kb_crash_where(at, crash->trace, KB_CRASH_TRACE, crash->pc, crash->why, in_code);
    }
    kb_restarts_count(&s_restarts, image, kb_sys_restart_reason(), crash ? (int64_t)crash->uptime_s : -1,
                      crash ? at : NULL);
    nvs_set_blob(h, K_RESTARTS, &s_restarts, sizeof(s_restarts));
}

static void sys_init(void)
{
    kb_crash_init();
    nvs_handle_t h;
    if (nvs_open(NS_SYS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    uint32_t boots = 0;
    nvs_get_u32(h, "boots", &boots);
    s_boot_count = boots + 1;
    nvs_set_u32(h, "boots", s_boot_count);
    size_t len = sizeof(s_recorded_reason);
    if (nvs_get_str(h, "reason", s_recorded_reason, &len) != ESP_OK) {
        s_recorded_reason[0] = '\0';
    }
    nvs_erase_key(h, "reason");
    // The chip tells a low-voltage restart apart; a crash that unsteady
    // power causes looks like any other. Counted until the power is
    // connected again, which is when someone has fixed it.
    esp_reset_reason_t rr = esp_reset_reason();
    if (rr == ESP_RST_POWERON) {
        nvs_erase_key(h, "bo_n");
        nvs_erase_key(h, "bo_at");
    } else {
        nvs_get_u32(h, "bo_n", &s_brownouts);
        nvs_get_i64(h, "bo_at", &s_brownout_at);
    }
    if (rr == ESP_RST_BROWNOUT) {
        s_brownouts++;
        nvs_set_u32(h, "bo_n", s_brownouts);
        s_brownout_at = 0;
        nvs_erase_key(h, "bo_at");
        s_brownout_pending = true;
    }
    count_restart(h);
    nvs_commit(h);
    nvs_close(h);
    kb_sys_clock_known();
}

esp_err_t kb_settings_init(void)
{
    s_lock = xSemaphoreCreateRecursiveMutex();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES) {
        // The partition is full of stale pages: the only way to boot is to
        // erase it. Settings are lost; say so loudly.
        ESP_LOGE(TAG, "NVS is full and was erased; settings are lost");
        nvs_flash_erase();
        err = nvs_flash_init();
    } else if (err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // Written by a newer ESP-IDF. Never erase it: a later version that
        // understands it may still run. Run without settings until then.
        ESP_LOGE(TAG, "NVS was written by a newer ESP-IDF; settings are not readable by this version");
        return err;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
        return err;
    }
    sys_init();
    return ESP_OK;
}

cJSON *kb_settings_load(const char *key)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    char *text = read_text(key, NULL);
    xSemaphoreGiveRecursive(s_lock);
    if (!text) {
        return NULL;
    }
    cJSON *doc = cJSON_Parse(text);
    if (!doc) {
        ESP_LOGW(TAG, "Settings document %s is not valid JSON; keeping it as is", key);
    }
    free(text);
    return doc;
}

cJSON *kb_settings_load_obj(const char *key)
{
    if (!kb_settings_exists(key)) {
        return cJSON_CreateObject();
    }
    cJSON *doc = kb_settings_load(key);
    if (doc && !cJSON_IsObject(doc)) {
        cJSON_Delete(doc);
        return NULL;
    }
    return doc;
}

esp_err_t kb_settings_save(const char *key, const cJSON *doc)
{
    if (!kb_settings_key_valid(key) || !doc) {
        return ESP_ERR_INVALID_ARG;
    }
    char *text = cJSON_PrintUnformatted(doc);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = write_text(key, text, strlen(text));
    xSemaphoreGiveRecursive(s_lock);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Saving settings document %s failed: %s", key, esp_err_to_name(err));
    }
    free(text);
    return err;
}

esp_err_t kb_settings_erase(const char *key)
{
    nvs_handle_t h;
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = nvs_open(NS_SETTINGS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_erase_key(h, key);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
        nvs_commit(h);
        nvs_close(h);
    }
    s_generation++;
    xSemaphoreGiveRecursive(s_lock);
    return err;
}

esp_err_t kb_settings_erase_all(void)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    esp_err_t err = nvs_flash_erase();
    s_generation++;
    return err;
}

bool kb_settings_exists(const char *key)
{
    nvs_handle_t h;
    if (nvs_open(NS_SETTINGS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t len = 0;
    bool found = nvs_get_blob(h, key, NULL, &len) == ESP_OK;
    nvs_close(h);
    return found;
}

void kb_settings_foreach(const char *prefix, kb_settings_key_cb cb, void *ctx)
{
    // Collect first: the callback may save documents, which would disturb
    // a running iterator.
    char (*keys)[16] = calloc(128, 16);
    if (!keys) {
        return;
    }
    int n = 0;
    size_t plen = prefix ? strlen(prefix) : 0;
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    nvs_iterator_t it = NULL;
    esp_err_t res = nvs_entry_find(NVS_DEFAULT_PART_NAME, NS_SETTINGS, NVS_TYPE_BLOB, &it);
    while (res == ESP_OK && n < 128) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (strncmp(info.key, prefix ? prefix : "", plen) == 0) {
            strlcpy(keys[n++], info.key, 16);
        }
        res = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    xSemaphoreGiveRecursive(s_lock);
    for (int i = 0; i < n; i++) {
        cb(keys[i], ctx);
    }
    free(keys);
}

bool kb_settings_get_str(const char *key, const char *field, char *out, size_t len)
{
    cJSON *doc = kb_settings_load(key);
    const char *v = kb_json_str(doc, field, NULL);
    if (v) {
        strlcpy(out, v, len);
    }
    cJSON_Delete(doc);
    return v != NULL;
}

esp_err_t kb_settings_set_str(const char *key, const char *field, const char *value)
{
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    cJSON *doc = kb_settings_load_obj(key);
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (doc) {
        kb_json_set_str(doc, field, value);
        err = kb_settings_save(key, doc);
        cJSON_Delete(doc);
    }
    xSemaphoreGiveRecursive(s_lock);
    return err;
}

// ---- Backup and restore ------------------------------------------------

static void collect_text(const char *key, void *ctx)
{
    char *text = read_text(key, NULL);
    if (text) {
        cJSON_AddStringToObject((cJSON *)ctx, key, text);
        free(text);
    }
}

char *kb_settings_backup(const char *bridge_id, const char *firmware, int64_t now, size_t *len)
{
    cJSON *texts = cJSON_CreateObject();
    kb_settings_foreach("", collect_text, texts);
    cJSON *backup = kb_backup_build(bridge_id, firmware, now, texts);
    cJSON_Delete(texts);
    char *out = cJSON_Print(backup);
    cJSON_Delete(backup);
    if (out && len) {
        *len = strlen(out);
    }
    return out;
}

esp_err_t kb_settings_restore_check(const char *text, size_t len, const char *my_bridge_id,
                                    const char *my_firmware, cJSON **summary)
{
    cJSON *backup = kb_backup_parse(text, len);
    if (!backup) {
        return ESP_ERR_INVALID_ARG;
    }
    if (summary) {
        *summary = kb_backup_summary(backup, my_bridge_id, my_firmware);
    }
    cJSON_Delete(backup);
    return ESP_OK;
}

static void erase_key(const char *key, void *ctx)
{
    (void)ctx;
    kb_settings_erase(key);
}

esp_err_t kb_settings_restore(const char *text, size_t len)
{
    cJSON *backup = kb_backup_parse(text, len);
    if (!backup) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    // Tokens belong to the old sign-ins; the bridge signs in again with
    // the restored accounts.
    kb_settings_foreach("", erase_key, NULL);
    esp_err_t err = ESP_OK;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(backup, "docs"))
    {
        esp_err_t e = kb_settings_save(it->string, it);
        if (e != ESP_OK) {
            err = e;
        }
    }
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(backup, "raw"))
    {
        esp_err_t e = write_text(it->string, it->valuestring, strlen(it->valuestring));
        if (e != ESP_OK) {
            err = e;
        }
    }
    xSemaphoreGiveRecursive(s_lock);
    cJSON_Delete(backup);
    return err;
}

// ---- System records ----------------------------------------------------

uint32_t kb_sys_boot_count(void)
{
    return s_boot_count;
}

void kb_sys_set_restart_reason(const char *reason)
{
    kb_sys_set_str("reason", reason);
}

const char *kb_sys_recorded_restart_reason(void)
{
    return s_recorded_reason;
}

void kb_sys_clock_known(void)
{
    time_t now = time(NULL);
    if (!s_brownout_pending || now < 1700000000) {
        return;
    }
    s_brownout_pending = false;
    s_brownout_at = (int64_t)now - esp_timer_get_time() / 1000000;
    nvs_handle_t h;
    if (nvs_open(NS_SYS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i64(h, "bo_at", s_brownout_at);
        nvs_commit(h);
        nvs_close(h);
    }
}

uint32_t kb_sys_brownouts(int64_t *last_at)
{
    if (last_at) {
        *last_at = s_brownout_at;
    }
    return s_brownouts;
}

void kb_sys_restarts(kb_restarts_t *out)
{
    *out = s_restarts;
}

void kb_sys_restarts_clear(void)
{
    kb_restarts_clear(&s_restarts);
    nvs_handle_t h;
    if (nvs_open(NS_SYS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, K_RESTARTS, &s_restarts, sizeof(s_restarts));
        nvs_commit(h);
        nvs_close(h);
    }
}

const char *kb_sys_restart_reason(void)
{
    // The recorded reason is for a restart the firmware makes; a crash in
    // the moment before it is still a crash.
    if (s_recorded_reason[0] && esp_reset_reason() == ESP_RST_SW) {
        return s_recorded_reason;
    }
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:
        return "power_on";
    case ESP_RST_EXT:
        return "reset_button";
    case ESP_RST_SW:
        return "restart";
    case ESP_RST_PANIC:
        return "crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return "watchdog";
    case ESP_RST_BROWNOUT:
        return "brownout";
    default:
        return "unknown";
    }
}

esp_err_t kb_sys_set_str(const char *key, const char *value)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS_SYS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = value ? nvs_set_str(h, key, value) : nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

bool kb_sys_get_str(const char *key, char *out, size_t len)
{
    nvs_handle_t h;
    if (nvs_open(NS_SYS, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_get_str(h, key, out, &len) == ESP_OK;
    nvs_close(h);
    return ok;
}

// ---- Factory data ("fctry" partition) -------------------------------------
// Pairing codes. Never part of settings, backups or resets.

#define FCTRY_PART "fctry"
#define NS_FCTRY "kb_fctry"

static bool fctry_ready(void)
{
    static bool ready;
    if (!ready) {
        esp_err_t err = nvs_flash_init_partition(FCTRY_PART);
        if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            nvs_flash_erase_partition(FCTRY_PART);
            err = nvs_flash_init_partition(FCTRY_PART);
        }
        ready = err == ESP_OK;
    }
    return ready;
}

bool kb_fctry_get_str(const char *key, char *out, size_t len)
{
    nvs_handle_t h;
    if (!fctry_ready() || nvs_open_from_partition(FCTRY_PART, NS_FCTRY, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    bool ok = nvs_get_str(h, key, out, &len) == ESP_OK;
    nvs_close(h);
    return ok;
}

esp_err_t kb_fctry_set_str(const char *key, const char *value)
{
    nvs_handle_t h;
    if (!fctry_ready()) {
        return ESP_ERR_NVS_NOT_INITIALIZED;
    }
    esp_err_t err = nvs_open_from_partition(FCTRY_PART, NS_FCTRY, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(h, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}
