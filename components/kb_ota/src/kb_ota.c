// SPDX-License-Identifier: GPL-3.0-or-later
//
// Firmware updates. An image is written to the slot that isn't running and
// inspected there (kb_ota_slot.h) before the boot slot changes: it has to be
// whole and, unless somebody switched Official Versions Only off, signed by
// the project. The new image boots on
// trial and is kept only when its self-test passes: Wi-Fi up, and the
// units that answered on the local network before the update answer again,
// there or through their cloud.

#include "kb_ota.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_config_gen.h"
#include "kb_core.h"
#include "kb_net.h"
#include "kb_ota_rules.h"
#include "kb_ota_slot.h"
#include "kb_settings.h"
#include "sdkconfig.h"

static const char *TAG = "ota";

#define SELF_TEST_MS (5 * 60 * 1000)
// The self-test reads settings and logs the units it waits for. 3 KB
// overflowed on a classic ESP32 (0.2.0), and a crash there rolls the
// update back, so it keeps a wide margin; the stack is freed once the
// self-test ends.
#define SELF_TEST_STACK 6144
#define CHECK_MAX_BODY (48 * 1024)

// The daily look for a new version. The first one comes soon after a start,
// but not with everything else, and not from every bridge at the same
// moment after a power cut.
#define LOOK_FIRST (5 * 60)
#define LOOK_SPREAD (10 * 60)
#define LOOK_AGAIN 3600     // after one that failed
#define LOOK_CHANNEL 60     // after another channel was chosen
// One TLS handshake with certificate checks runs on it.
#define LOOK_STACK 7168
// Nobody waits for it, so it needs what the connection takes at most
// (28 KB), its stack, and 17 KB for everything else meanwhile.
#define LOOK_FREE (52 * 1024)
#define LOOK_BLOCK (20 * 1024)
#define LOOK_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#define HEADER_BYTES (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t))

#ifndef KB_MATTER_REF
#define KB_MATTER_REF ""
#endif
#ifndef KB_HOMEKIT_REF
#define KB_HOMEKIT_REF ""
#endif

static struct {
    kb_ota_phase_t phase;
    int pct;
    char error[20];
    char detail[16]; // with wrong_chip the image's chip, with wrong_build its flash size
    char version[32];
    bool busy;
    bool trial;
    char previous[32];
    kb_ota_listener_t listener;
    void *listener_ctx;

    // An upload or download in progress.
    const esp_partition_t *part;
    bool any;   // Official Versions Only was off when it started
    bool older; // going back from an own build: the version needn't be newer
    esp_ota_handle_t handle;
    bool begun;
    size_t total;
    size_t written;
    uint8_t head[HEADER_BYTES];
    size_t head_len;

    // The last release check, under s_check: the daily look and a page's
    // check can end at the same time.
    int64_t answered_s; // the uptime at the channel's last answer, -1 without one
    char update[32];    // the version that can be installed as an update, or ""
    char latest[32];
    char asset_url[256];
    size_t asset_size; // from release.json; 0 when it doesn't say
    bool back;         // the way back from an own build, newer or not
} s = {.answered_s = -1};

static StaticSemaphore_t s_check_mem;
static SemaphoreHandle_t s_check; // made by kb_ota_boot
static esp_timer_handle_t s_look;

static void check_lock(void)
{
    xSemaphoreTake(s_check, portMAX_DELAY);
}

static void check_unlock(void)
{
    xSemaphoreGive(s_check);
}

static int64_t uptime_s(void)
{
    return esp_timer_get_time() / 1000000;
}

static void look_in(int64_t seconds)
{
    if (s_look) {
        esp_timer_stop(s_look);
        esp_timer_start_once(s_look, (uint64_t)seconds * 1000000);
    }
}

// ---- Names ---------------------------------------------------------------------

const char *kb_ota_chip_slug(void)
{
    return CONFIG_IDF_TARGET;
}

const char *kb_ota_build_name(void)
{
    return CONFIG_KB_OTA_BUILD[0] ? CONFIG_KB_OTA_BUILD : CONFIG_IDF_TARGET;
}

// ---- Release source ----------------------------------------------------------------
//
// The release check asks the chosen channel's address (config/user_config.h)
// for a release in the shape of GitHub's API: Stable reads KB_CFG_OTA_URL,
// Beta KB_CFG_OTA_BETA_URL, offered only when a build sets it. A custom
// server may use its own CA (KB_CFG_OTA_CA_PEM) for itself; anything on
// another host, such as GitHub's download servers, is checked against the
// public CAs. Images are inspected the same way whatever the server, so
// plain http is allowed too.

#define BETA_OFFERED (KB_CFG_OTA_BETA_URL[0] != '\0')

// The chosen channel, kept in the "ota" settings document. One this build
// doesn't offer reads Stable and stays stored.
static const char *channel(void)
{
    char v[16] = "";
    kb_settings_get_str("ota", "channel", v, sizeof(v));
    return otar_channel(v, BETA_OFFERED);
}

const char *kb_ota_channel(void)
{
    return channel();
}

static const char *release_url(void)
{
    return strcmp(channel(), "beta") == 0 ? KB_CFG_OTA_BETA_URL : KB_CFG_OTA_URL;
}

// Whether the chosen channel is the project's own, not a custom build's.
static bool release_official(void)
{
    return strcmp(channel(), "beta") == 0 ? KB_CFG_OTA_BETA_OFFICIAL : KB_CFG_OTA_OFFICIAL;
}

// ---- Official Versions Only --------------------------------------------------------
//
// On from the start; off in a build that updates from a server of its own
// (KB_OTA_URL). Only a choice that differs from the build's own start is
// stored, so a bridge that comes from a version without the switch, or
// can't read its settings, has the start of the build it runs.

#define ANY_FIELD "any_image"

static bool signed_only(void)
{
    cJSON *doc = kb_settings_load("ota");
    const cJSON *any = cJSON_GetObjectItemCaseSensitive(doc, ANY_FIELD);
    const bool on = otar_signed_only(cJSON_IsBool(any) ? cJSON_IsTrue(any) : -1, KB_CFG_OTA_OFFICIAL);
    cJSON_Delete(doc);
    return on;
}

// Looked up once, since it means reading the whole image.
int kb_ota_official(void)
{
    static int8_t official = -1;
    if (official < 0) {
        const esp_partition_t *run = esp_ota_get_running_partition();
        const slot_image_t is = slot_inspect(run, run->size);
        if (is == SLOT_UNCHECKED) {
            return -1; // asked again next time
        }
        official = is == SLOT_OFFICIAL;
    }
    return official;
}

// Whether the running image is known to be somebody's own build.
static bool own_build(void)
{
    return kb_ota_official() == 0;
}

static bool same_host(const char *a, const char *b)
{
    const char *pa = strstr(a, "://"), *pb = strstr(b, "://");
    if (!pa || !pb) {
        return false;
    }
    pa += 3;
    pb += 3;
    size_t la = strcspn(pa, "/:?"), lb = strcspn(pb, "/:?");
    return la == lb && strncasecmp(pa, pb, la) == 0;
}

static void set_tls(esp_http_client_config_t *c, const char *url)
{
    if (KB_CFG_OTA_CA_PEM && (same_host(url, KB_CFG_OTA_URL) || (BETA_OFFERED && same_host(url, KB_CFG_OTA_BETA_URL)))) {
        c->cert_pem = KB_CFG_OTA_CA_PEM;
    } else {
        c->crt_bundle_attach = esp_crt_bundle_attach;
    }
}

static bool is_https(const char *url)
{
    return strncasecmp(url, "https://", 8) == 0;
}

const char *kb_ota_chip_name(void)
{
#if CONFIG_IDF_TARGET_ESP32
    return "ESP32";
#elif CONFIG_IDF_TARGET_ESP32S3
    return "ESP32-S3";
#elif CONFIG_IDF_TARGET_ESP32C6
    return "ESP32-C6";
#else
    return CONFIG_IDF_TARGET;
#endif
}

// The chip an image was built for, named as kb_ota_chip_name() names ours.
static const char *chip_name_for(uint16_t id)
{
    switch (id) {
    case ESP_CHIP_ID_ESP32:
        return "ESP32";
    case ESP_CHIP_ID_ESP32S2:
        return "ESP32-S2";
    case ESP_CHIP_ID_ESP32C3:
        return "ESP32-C3";
    case ESP_CHIP_ID_ESP32S3:
        return "ESP32-S3";
    case ESP_CHIP_ID_ESP32C6:
        return "ESP32-C6";
    case ESP_CHIP_ID_ESP32H2:
        return "ESP32-H2";
    default:
        return "unknown";
    }
}

const char *kb_ota_version(void)
{
    return esp_app_get_description()->version;
}

static const char *phase_name(kb_ota_phase_t p)
{
    static const char *names[] = {"idle", "download", "upload", "verify", "restart", "confirm", "done", "rejected"};
    return p <= KB_OTA_REJECTED ? names[p] : "idle";
}

void kb_ota_set_listener(kb_ota_listener_t cb, void *ctx)
{
    s.listener_ctx = ctx;
    s.listener = cb;
}

static void notify(void)
{
    if (s.listener) {
        s.listener(s.listener_ctx);
    }
}

static void set_phase(kb_ota_phase_t phase, const char *error)
{
    s.phase = phase;
    // "wrong_chip ESP32-S3": the code, then what the image is for.
    const char *space = error ? strchr(error, ' ') : NULL;
    snprintf(s.error, sizeof(s.error), "%.*s", space ? (int)(space - error) : 19, error ? error : "");
    strlcpy(s.detail, space ? space + 1 : "", sizeof(s.detail));
    notify();
}

static void set_pct(size_t done, size_t total)
{
    int pct = total ? (int)((uint64_t)done * 100 / total) : -1;
    if (pct > 100) {
        pct = 100;
    }
    if (pct != s.pct) {
        s.pct = pct;
        if (pct % 2 == 0 || pct == 100) {
            notify();
        }
    }
}

bool kb_ota_busy(void)
{
    return s.busy;
}

esp_err_t kb_ota_set_channel(const char *id)
{
    if (!otar_channel_offered(id, BETA_OFFERED)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (s.busy) {
        return ESP_ERR_INVALID_STATE;
    }
    // The last check was another channel's: Install must not use it.
    check_lock();
    const bool had = s.update[0];
    s.latest[0] = '\0';
    s.update[0] = '\0';
    s.asset_url[0] = '\0';
    s.asset_size = 0;
    s.back = false;
    s.answered_s = -1;
    const esp_err_t err = kb_settings_set_str("ota", "channel", id);
    check_unlock();
    if (had) {
        notify();
    }
    look_in(LOOK_CHANNEL); // unless the page has asked by then
    // A storage failure must not read as "busy".
    return err == ESP_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t kb_ota_set_signed_only(bool on)
{
    if (s.busy) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *doc = kb_settings_load_obj("ota");
    if (!doc) {
        return ESP_FAIL;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(doc, ANY_FIELD);
    if (on != otar_signed_only(-1, KB_CFG_OTA_OFFICIAL)) {
        cJSON_AddBoolToObject(doc, ANY_FIELD, !on);
    }
    esp_err_t err = kb_settings_save("ota", doc);
    cJSON_Delete(doc);
    if (err != ESP_OK) {
        return ESP_FAIL;
    }
    ESP_LOGW(TAG, "Official Versions Only is %s", on ? "on" : "off: firmware the project didn't sign can be installed");
    if (s.phase == KB_OTA_REJECTED) {
        set_phase(KB_OTA_IDLE, NULL); // refused by the rule there was
    }
    return ESP_OK;
}

// ---- JSON ------------------------------------------------------------------------

cJSON *kb_ota_progress_json(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "phase", phase_name(s.phase));
    // A download whose size is unknown has no percentage (pct < 0).
    if ((s.phase == KB_OTA_DOWNLOAD || s.phase == KB_OTA_UPLOAD) && s.pct >= 0) {
        cJSON_AddNumberToObject(o, "pct", s.pct);
    } else {
        cJSON_AddNullToObject(o, "pct");
    }
    if (s.error[0]) {
        cJSON_AddStringToObject(o, "error", s.error);
    } else {
        cJSON_AddNullToObject(o, "error");
    }
    if (strcmp(s.error, "wrong_chip") == 0) {
        cJSON_AddStringToObject(o, "image_chip", s.detail);
        cJSON_AddStringToObject(o, "chip", kb_ota_chip_name());
    } else if (strcmp(s.error, "wrong_build") == 0) {
        cJSON_AddStringToObject(o, "image_flash", s.detail);
        cJSON_AddStringToObject(o, "flash", CONFIG_ESPTOOLPY_FLASHSIZE);
    }
    if (s.version[0]) {
        cJSON_AddStringToObject(o, "version", s.version);
    } else {
        cJSON_AddNullToObject(o, "version");
    }
    return o;
}

cJSON *kb_ota_firmware_json(void)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "version", kb_ota_version());
    cJSON_AddStringToObject(o, "slot", esp_ota_get_running_partition()->label);
    if (s.previous[0]) {
        cJSON_AddStringToObject(o, "previous", s.previous);
    } else {
        cJSON_AddNullToObject(o, "previous");
    }
    char source[96];
    const char *ch = channel();
    otar_source_name(strcmp(ch, "beta") == 0 ? KB_CFG_OTA_BETA_URL : KB_CFG_OTA_URL, source, sizeof(source));
    cJSON_AddStringToObject(o, "source", source);
    cJSON_AddStringToObject(o, "channel", ch);
    cJSON *chs = cJSON_AddArrayToObject(o, "channels");
    cJSON_AddItemToArray(chs, cJSON_CreateString("stable"));
    if (BETA_OFFERED) {
        cJSON_AddItemToArray(chs, cJSON_CreateString("beta"));
    }
    cJSON_AddStringToObject(o, "chip", kb_ota_chip_name());
    // The build's part of a release file's name, so the page can say which
    // file to upload.
    cJSON_AddStringToObject(o, "build", kb_ota_build_name());
    cJSON_AddBoolToObject(o, "signed_only", signed_only());
    cJSON_AddItemToObject(o, "ota", kb_ota_progress_json());
    return o;
}

static int month_of(const char *mon)
{
    static const char *m = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *p = strstr(m, mon);
    return p && mon[0] ? (int)((p - m) / 3) + 1 : 0;
}

cJSON *kb_ota_bridge_json(void)
{
    const esp_app_desc_t *d = esp_app_get_description();
    const esp_partition_t *run = esp_ota_get_running_partition();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "version", d->version);
    cJSON_AddStringToObject(o, "slot", run->label);
    // __DATE__ is "Dec 15 2026".
    char mon[4] = {0};
    int day = 0, year = 0;
    char built[48];
    if (sscanf(d->date, "%3s %d %d", mon, &day, &year) == 3) {
        snprintf(built, sizeof(built), "%04d-%02d-%02d %.8s", year, month_of(mon), day, d->time);
    } else {
        snprintf(built, sizeof(built), "%.11s %.8s", d->date, d->time);
    }
    cJSON_AddStringToObject(o, "built", built);
    cJSON_AddStringToObject(o, "idf", d->idf_ver);
    if (KB_MATTER_REF[0]) {
        cJSON_AddStringToObject(o, "matter", KB_MATTER_REF);
    } else {
        cJSON_AddNullToObject(o, "matter");
    }
    cJSON_AddStringToObject(o, "homekit", KB_HOMEKIT_REF);
    esp_image_metadata_t meta;
    const esp_partition_pos_t pos = {.offset = run->address, .size = run->size};
    if (esp_image_get_metadata(&pos, &meta) == ESP_OK) {
        cJSON_AddNumberToObject(o, "image_size", meta.image_len);
    } else {
        cJSON_AddNullToObject(o, "image_size");
    }
    cJSON_AddNumberToObject(o, "slot_size", run->size);
    return o;
}

// ---- Boot and self-test ----------------------------------------------------------------

void kb_ota_boot(void)
{
    s_check = xSemaphoreCreateMutexStatic(&s_check_mem);
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        s.trial = true;
        s.phase = KB_OTA_CONFIRM;
        strlcpy(s.version, kb_ota_version(), sizeof(s.version));
        ESP_LOGI(TAG, "Version %s is on trial until its self-test passes", kb_ota_version());
    }
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t d;
    if (other && esp_ota_get_partition_description(other, &d) == ESP_OK) {
        esp_ota_img_states_t ost;
        if (esp_ota_get_state_partition(other, &ost) != ESP_OK ||
            (ost != ESP_OTA_IMG_INVALID && ost != ESP_OTA_IMG_ABORTED)) {
            strlcpy(s.previous, d.version, sizeof(s.previous));
        }
    }
}

bool kb_ota_on_trial(void)
{
    return s.trial;
}

static bool units_back(const char *ids)
{
    char buf[512];
    strlcpy(buf, ids, sizeof(buf));
    char *save = NULL;
    for (char *id = strtok_r(buf, ",", &save); id; id = strtok_r(NULL, ",", &save)) {
        kb_unit_info_t *u = malloc(sizeof(*u));
        if (!u) {
            return false;
        }
        // A unit this version doesn't run can't answer: one it no longer
        // knows, or one that needs a full bridge when this one is reduced.
        bool found = kb_core_unit_find(id, u);
        // An answer through the cloud counts as well: a module can be off the
        // network for minutes, which is no fault of this version's.
        bool ok = !found || !u->supported || u->health.last_ok_ms > 0;
        free(u);
        if (!ok) {
            return false;
        }
    }
    return true;
}

static void self_test_task(void *arg)
{
    (void)arg;
    char ids[512] = "";
    kb_sys_get_str("ota_units", ids, sizeof(ids));
    char ssid[33];
    bool need_wifi = kb_net_saved_ssid(ssid, sizeof(ssid));
    int64_t deadline = esp_timer_get_time() / 1000 + SELF_TEST_MS;
    ESP_LOGI(TAG, "Self-test: waiting for Wi-Fi%s%s", ids[0] ? " and units " : "", ids);
    while (esp_timer_get_time() / 1000 < deadline) {
        if ((!need_wifi || kb_net_connected()) && units_back(ids)) {
            esp_ota_mark_app_valid_cancel_rollback();
            s.trial = false;
            kb_sys_set_str("ota_units", "");
            ESP_LOGI(TAG, "Self-test passed; version %s is kept (%u bytes of stack left)", kb_ota_version(),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
            set_phase(KB_OTA_DONE, NULL);
            vTaskDelete(NULL);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    ESP_LOGE(TAG, "Self-test failed: %s; going back to the previous version",
             need_wifi && !kb_net_connected() ? "no Wi-Fi" : "units not answering");
    kb_sys_set_restart_reason("rollback");
    vTaskDelay(pdMS_TO_TICKS(500));
    slot_go_back();
    vTaskDelete(NULL);
}

void kb_ota_self_test_start(void)
{
    if (s.trial) {
        xTaskCreate(self_test_task, "kb_selftest", SELF_TEST_STACK, NULL, 3, NULL);
    }
}

// Before restarting into a new image: remember which units answer locally
// now, so the new image's self-test waits for those and no others.
static void prepare_restart(void)
{
    char ids[512];
    kb_core_local_units(ids, sizeof(ids));
    kb_sys_set_str("ota_units", ids);
    kb_sys_set_restart_reason("update");
}

static void restart_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static void restart_soon(void)
{
    set_phase(KB_OTA_RESTART, NULL);
    if (xTaskCreate(restart_task, "kb_ota_rst", 2048, NULL, 5, NULL) != pdPASS) {
        esp_restart(); // the image is in place; better now than never
    }
}

// Inspects the image just written to the idle slot, `size` bytes of it, and
// has it start next. NULL, or the error code of what is wrong with it.
static const char *take_image(size_t size)
{
    const slot_image_t is = slot_inspect(s.part, size);
    if (is == SLOT_DAMAGED) {
        return "damaged";
    }
    if (is == SLOT_UNCHECKED) {
        return "install_failed";
    }
    if (is != SLOT_OFFICIAL && !s.any) {
        return is == SLOT_UNSIGNED ? "unsigned" : "bad_signature";
    }
    esp_err_t err = slot_select(s.part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "The new version can't be started: %s", esp_err_to_name(err));
        return "install_failed";
    }
    if (is == SLOT_OFFICIAL) {
        ESP_LOGI(TAG, "Signature checked; restarting into %s", s.version);
    } else {
        ESP_LOGW(TAG, "Version %s isn't signed by the project; restarting into it, as Official Versions Only is off",
                 s.version);
    }
    return NULL;
}

// ---- Upload ------------------------------------------------------------------------------

esp_err_t kb_ota_upload_begin(size_t size, char *err, size_t err_len)
{
    if (s.busy) {
        strlcpy(err, "busy", err_len);
        return ESP_ERR_INVALID_STATE;
    }
    s.part = esp_ota_get_next_update_partition(NULL);
    if (!s.part || size < HEADER_BYTES || size > s.part->size) {
        strlcpy(err, "not_firmware", err_len);
        return ESP_ERR_INVALID_SIZE;
    }
    s.busy = true;
    s.any = !signed_only();
    s.begun = false;
    s.total = size;
    s.written = 0;
    s.head_len = 0;
    s.pct = 0;
    s.version[0] = '\0';
    ESP_LOGI(TAG, "Upload started (%u bytes)", (unsigned)size);
    set_phase(KB_OTA_UPLOAD, NULL);
    return ESP_OK;
}

static esp_err_t reject(char *err, size_t err_len, const char *code, const char *detail)
{
    if (detail) {
        snprintf(err, err_len, "%s %s", code, detail);
    } else {
        strlcpy(err, code, err_len);
    }
    ESP_LOGW(TAG, "Image rejected: %s", err);
    set_phase(KB_OTA_REJECTED, err);
    return ESP_FAIL;
}

// The flash size a build is made for, as its image header records it. The
// 4 MB and 8 MB ESP32 builds differ in partition layout, so one must not
// replace the other.
static const char *flash_size_name(uint8_t spi_size)
{
    switch (spi_size) {
    case ESP_IMAGE_FLASH_SIZE_1MB:
        return "1MB";
    case ESP_IMAGE_FLASH_SIZE_2MB:
        return "2MB";
    case ESP_IMAGE_FLASH_SIZE_4MB:
        return "4MB";
    case ESP_IMAGE_FLASH_SIZE_8MB:
        return "8MB";
    case ESP_IMAGE_FLASH_SIZE_16MB:
        return "16MB";
    case ESP_IMAGE_FLASH_SIZE_32MB:
        return "32MB";
    default:
        return "?";
    }
}

static esp_err_t check_head(char *err, size_t err_len)
{
    const esp_image_header_t *h = (const esp_image_header_t *)s.head;
    const esp_app_desc_t *d = (const esp_app_desc_t *)(s.head + sizeof(esp_image_header_t) +
                                                       sizeof(esp_image_segment_header_t));
    if (h->magic != ESP_IMAGE_HEADER_MAGIC || d->magic_word != ESP_APP_DESC_MAGIC_WORD) {
        return reject(err, err_len, "not_firmware", NULL);
    }
    if (h->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) {
        return reject(err, err_len, "wrong_chip", chip_name_for(h->chip_id));
    }
    if (strncmp(d->project_name, "kazebridge32", sizeof(d->project_name)) != 0) {
        return reject(err, err_len, "not_firmware", NULL);
    }
    const char *img_flash = flash_size_name(h->spi_size);
    if (strcmp(img_flash, CONFIG_ESPTOOLPY_FLASHSIZE) != 0) {
        char detail[16];
        snprintf(detail, sizeof(detail), "%s", img_flash);
        return reject(err, err_len, "wrong_build", detail);
    }
    strlcpy(s.version, d->version, sizeof(s.version));
    ESP_LOGI(TAG, "Image is version %s for %s", s.version, kb_ota_chip_name());
    notify();
    return ESP_OK;
}

esp_err_t kb_ota_upload_write(const void *data, size_t len, char *err, size_t err_len)
{
    if (!s.busy || s.phase != KB_OTA_UPLOAD) {
        strlcpy(err, "busy", err_len);
        return ESP_ERR_INVALID_STATE;
    }
    const uint8_t *p = data;
    if (!s.begun) {
        size_t take = HEADER_BYTES - s.head_len;
        if (take > len) {
            take = len;
        }
        memcpy(s.head + s.head_len, p, take);
        s.head_len += take;
        p += take;
        len -= take;
        if (s.head_len < HEADER_BYTES) {
            return ESP_OK;
        }
        if (check_head(err, err_len) != ESP_OK) {
            return ESP_FAIL;
        }
        if (esp_ota_begin(s.part, OTA_WITH_SEQUENTIAL_WRITES, &s.handle) != ESP_OK) {
            return reject(err, err_len, "not_firmware", NULL);
        }
        s.begun = true;
        if (esp_ota_write(s.handle, s.head, HEADER_BYTES) != ESP_OK) {
            return reject(err, err_len, "not_firmware", NULL);
        }
        s.written = HEADER_BYTES;
    }
    if (len && esp_ota_write(s.handle, p, len) != ESP_OK) {
        return reject(err, err_len, "not_firmware", NULL);
    }
    s.written += len;
    set_pct(s.written, s.total);
    return ESP_OK;
}

void kb_ota_upload_abort(void)
{
    if (s.begun) {
        esp_ota_abort(s.handle);
    }
    s.begun = false;
    s.busy = false;
    if (s.phase == KB_OTA_UPLOAD) {
        set_phase(KB_OTA_IDLE, NULL);
    }
}

esp_err_t kb_ota_upload_end(char *err, size_t err_len)
{
    if (!s.begun || s.written != s.total) {
        kb_ota_upload_abort();
        strlcpy(err, "not_firmware", err_len);
        return ESP_FAIL;
    }
    set_phase(KB_OTA_VERIFY, NULL);
    // All is written. This only closes the transfer, where esp_ota_end would
    // apply ESP-IDF's rule on signatures instead of ours (kb_ota_slot.h).
    esp_ota_abort(s.handle);
    s.begun = false;
    const char *why = take_image(s.total);
    if (why) {
        s.busy = false;
        return reject(err, err_len, why, NULL);
    }
    prepare_restart();
    restart_soon();
    return ESP_OK;
}

// ---- GitHub releases ------------------------------------------------------------------------

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} body_t;

static esp_err_t on_http(esp_http_client_event_t *ev)
{
    body_t *b = ev->user_data;
    if (!b) {
        return ESP_OK;
    }
    if (ev->event_id == HTTP_EVENT_HEADERS_SENT) {
        // A new request, such as the next hop of a redirect: only the last
        // answer's body counts.
        b->len = 0;
    } else if (ev->event_id == HTTP_EVENT_ON_DATA && esp_http_client_get_status_code(ev->client) == 200) {
        size_t need = b->len + ev->data_len + 1;
        if (need > CHECK_MAX_BODY) {
            return ESP_FAIL;
        }
        if (need > b->cap) {
            // Grow with the answer instead of reserving the limit up front.
            size_t cap = b->cap ? b->cap : 2048;
            while (cap < need) {
                cap *= 2;
            }
            cap = cap > CHECK_MAX_BODY ? CHECK_MAX_BODY : cap;
            char *nb = realloc(b->buf, cap);
            if (!nb) {
                return ESP_FAIL;
            }
            b->buf = nb;
            b->cap = cap;
        }
        memcpy(b->buf + b->len, ev->data, ev->data_len);
        b->len += ev->data_len;
        b->buf[b->len] = '\0';
    }
    return ESP_OK;
}

esp_err_t kb_ota_check(cJSON **result)
{
    *result = NULL;
    if (!kb_net_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    body_t b = {0};
    const char *url = release_url();
    // GitHub's latest-download URL redirects twice, the second time to a
    // signed URL of about 900 bytes.
    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = on_http,
        .user_data = &b,
        .timeout_ms = 10000,
        .buffer_size = 4096,
        .max_redirection_count = 4,
        .user_agent = "KazeBridge32",
    };
    set_tls(&cfg, url);
    bool tls = is_https(url);
    if (tls && !kb_core_tls_acquire(15000)) {
        free(b.buf);
        return ESP_ERR_TIMEOUT;
    }
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        if (tls) {
            kb_core_tls_release();
        }
        ESP_LOGW(TAG, "Release check failed: no memory");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(c, "Accept", "application/json, application/vnd.github+json;q=0.9, */*;q=0.5");
    esp_err_t err = esp_http_client_perform(c);
    int status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (tls) {
        kb_core_tls_release();
    }
    if (err != ESP_OK || status != 200 || !b.len) {
        ESP_LOGW(TAG, "Release check failed: %s, HTTP %d", esp_err_to_name(err), status);
        free(b.buf);
        return ESP_FAIL;
    }
    cJSON *rel = cJSON_Parse(b.buf);
    free(b.buf);
    if (!rel) {
        ESP_LOGW(TAG, "Release check: unreadable answer");
        return ESP_FAIL;
    }
    const char *tag = kb_json_str(rel, "tag_name", "");
    if (tag[0] == 'v') {
        tag++;
    }
    check_lock();
    if (url != release_url()) {
        // Another channel was chosen while this one answered.
        check_unlock();
        cJSON_Delete(rel);
        return ESP_ERR_INVALID_STATE;
    }
    strlcpy(s.latest, tag, sizeof(s.latest));
    char want[64];
    // The whole name must match: "-esp32" is also the start of "-esp32-4mb"
    // and of the installer's part files.
    snprintf(want, sizeof(want), "kazebridge32-%s-%s.bin", s.latest, kb_ota_build_name());
    s.asset_url[0] = '\0';
    s.asset_size = 0;
    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(rel, "assets"))
    {
        const char *img = kb_json_str(a, "browser_download_url", "");
        // An image comes over https, or over http only when the release
        // URL itself is http (a custom build's choice).
        bool scheme_ok = is_https(img) || (!is_https(url) && strncasecmp(img, "http://", 7) == 0);
        if (strcmp(kb_json_str(a, "name", ""), want) == 0 && scheme_ok) {
            strlcpy(s.asset_url, img, sizeof(s.asset_url));
            double size = kb_json_num(a, "size", 0);
            s.asset_size = size > 0 && size < 64 * 1024 * 1024 ? (size_t)size : 0;
        }
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "latest", s.latest);
    bool newer = kb_version_compare(s.latest, kb_ota_version()) > 0, official = release_official();
    const otar_offer_t offer = otar_offer(newer, !newer && official && own_build(), official);
    s.back = offer == OTAR_BACK;
    cJSON_AddBoolToObject(o, "available", offer != OTAR_NONE && s.asset_url[0]);
    const char *update = offer == OTAR_UPDATE && s.asset_url[0] ? s.latest : "";
    const bool changed = strcmp(s.update, update) != 0;
    strlcpy(s.update, update, sizeof(s.update));
    s.answered_s = uptime_s();
    // The page tells an older release from one with no file for this build.
    cJSON_AddBoolToObject(o, "newer", newer);
    cJSON_AddBoolToObject(o, "back", s.back);
    ESP_LOGI(TAG, "Latest release %s%s", s.latest, newer ? ", newer than this version" : "");
    check_unlock();
    if (changed) {
        notify();
    }
    cJSON *notes = cJSON_AddArrayToObject(o, "notes");
    const char *body = kb_json_str(rel, "body", "");
    // Bullets of the release body ("- " or "* ").
    while (*body && cJSON_GetArraySize(notes) < 12) {
        const char *eol = strpbrk(body, "\r\n");
        size_t n = eol ? (size_t)(eol - body) : strlen(body);
        while (n && (*body == ' ' || *body == '\t')) {
            body++;
            n--;
        }
        if (n > 2 && (body[0] == '-' || body[0] == '*') && body[1] == ' ') {
            char line[160];
            size_t l = n - 2 < sizeof(line) - 1 ? n - 2 : sizeof(line) - 1;
            memcpy(line, body + 2, l);
            line[l] = '\0';
            cJSON_AddItemToArray(notes, cJSON_CreateString(line));
        }
        body += n;
        while (*body == '\r' || *body == '\n') {
            body++;
        }
    }
    cJSON_Delete(rel);
    *result = o;
    return ESP_OK;
}

void kb_ota_update(char *out, size_t len)
{
    check_lock();
    strlcpy(out, s.update, len);
    check_unlock();
}

static void look_task(void *arg)
{
    (void)arg;
    cJSON *r = NULL;
    kb_ota_check(&r); // it says in the log how it went
    cJSON_Delete(r);
    vTaskDelete(NULL);
}

// On the timer's task, so it only decides.
static void on_look(void *arg)
{
    (void)arg;
    static bool told;
    const bool memory = heap_caps_get_free_size(LOOK_CAPS) >= LOOK_FREE && heap_caps_get_largest_free_block(LOOK_CAPS) >= LOOK_BLOCK;
    if (!memory && !told) {
        told = true;
        ESP_LOGI(TAG, "The daily look for a new version waits for more free memory");
    }
    if (xSemaphoreTake(s_check, 0) != pdTRUE) {
        look_in(LOOK_CHANNEL); // an answer is being noted
        return;
    }
    const int64_t answered_s = s.answered_s;
    check_unlock();
    const bool ready = memory && kb_net_connected() && !s.busy && !s.trial;
    const int64_t wait = otar_look_in(uptime_s(), answered_s, ready);
    // Once it has its answer, the next time around finds that a day must pass.
    look_in(wait ? wait : LOOK_AGAIN);
    if (!wait) {
        xTaskCreate(look_task, "kb_ota_look", LOOK_STACK, NULL, 1, NULL);
    }
}

void kb_ota_look_start(void)
{
    const esp_timer_create_args_t t = {.callback = on_look, .name = "kb_ota_look"};
    if (esp_timer_create(&t, &s_look) == ESP_OK) {
        look_in(LOOK_FIRST + esp_random() % LOOK_SPREAD);
    }
}

// arg: the image's URL, the task's own copy (a release check meanwhile
// rewrites s.asset_url).
static void download_task(void *arg)
{
    char *url = arg;
    esp_http_client_config_t http = {
        .url = url,
        .timeout_ms = 15000,
        .buffer_size = 4096,
        .buffer_size_tx = 2048,
        .keep_alive_enable = true,
        .user_agent = "KazeBridge32",
    };
    set_tls(&http, url);
    esp_https_ota_config_t cfg = {.http_config = &http};
    esp_https_ota_handle_t h = NULL;
    const char *fail = "download_failed";
    // Only a TLS download takes one of the bridge's TLS slots.
    bool tls = is_https(url);
    bool have_slot = tls && kb_core_tls_acquire(30000);
    esp_err_t err = (have_slot || !tls) ? esp_https_ota_begin(&cfg, &h) : ESP_ERR_TIMEOUT;
    if (err == ESP_OK) {
        esp_app_desc_t d;
        if (esp_https_ota_get_img_desc(h, &d) != ESP_OK || strcmp(d.project_name, "kazebridge32") != 0) {
            err = ESP_FAIL;
            fail = "not_firmware";
        } else if (!s.older && kb_version_compare(d.version, kb_ota_version()) <= 0) {
            // An older signed image offered as an update is refused, so a
            // server can't push a bridge back. An uploaded file can, and so
            // can the way back from an own build.
            ESP_LOGW(TAG, "Downloaded image %s is not newer than %s", d.version, kb_ota_version());
            err = ESP_FAIL;
            fail = "not_newer";
        } else {
            strlcpy(s.version, d.version, sizeof(s.version));
            notify();
        }
    }
    while (err == ESP_OK) {
        err = esp_https_ota_perform(h);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }
        err = ESP_OK;
        // A server sending the image in chunks gives no length (-1); the
        // size release.json lists stands in for it.
        int len = esp_https_ota_get_image_size(h);
        set_pct((size_t)esp_https_ota_get_image_len_read(h), len > 0 ? (size_t)len : s.asset_size);
    }
    if (err == ESP_OK && !esp_https_ota_is_complete_data_received(h)) {
        err = ESP_FAIL;
    }
    const size_t total = h ? (size_t)esp_https_ota_get_image_len_read(h) : 0;
    if (err == ESP_OK) {
        set_phase(KB_OTA_VERIFY, NULL);
    }
    // After a whole download too, this only closes it: esp_https_ota_finish
    // would apply ESP-IDF's rule on signatures instead of ours.
    if (h) {
        esp_https_ota_abort(h);
    }
    if (have_slot) {
        kb_core_tls_release();
    }
    if (err == ESP_OK) {
        // The same checks as an upload's, in the image as it was written.
        char why[48];
        const char *bad = NULL;
        if (esp_partition_read(s.part, 0, s.head, sizeof(s.head)) != ESP_OK) {
            bad = "install_failed";
        } else if (check_head(why, sizeof(why)) == ESP_OK) {
            bad = take_image(total);
        } else {
            err = ESP_FAIL; // check_head has said why
        }
        if (bad) {
            err = reject(why, sizeof(why), bad, NULL);
        }
    } else {
        ESP_LOGW(TAG, "Install failed: %s (%s)", fail, esp_err_to_name(err));
        set_phase(KB_OTA_REJECTED, fail);
    }
    if (err == ESP_OK) {
        prepare_restart();
        restart_soon();
    } else {
        s.busy = false;
    }
    free(url);
    vTaskDelete(NULL);
}

esp_err_t kb_ota_install_latest(const char *version)
{
    if (s.busy) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s.asset_url[0]) {
        cJSON *r = NULL;
        esp_err_t err = kb_ota_check(&r);
        cJSON_Delete(r);
        if (err != ESP_OK || !s.asset_url[0]) {
            return ESP_FAIL;
        }
    }
    // The daily look may end just now, with another release.
    char latest[sizeof(s.latest)];
    check_lock();
    strlcpy(latest, s.latest, sizeof(latest));
    char *url = strdup(s.asset_url);
    const bool back = s.back;
    check_unlock();
    if (version && strcmp(version, latest) != 0) {
        ESP_LOGW(TAG, "Not installing: the latest release is %s, not %s", latest, version);
        free(url);
        return ESP_ERR_INVALID_VERSION;
    }
    s.part = esp_ota_get_next_update_partition(NULL);
    if (!s.part) {
        free(url);
        return ESP_FAIL;
    }
    s.busy = true;
    // The way back leads to an official version, whatever the switch says.
    s.older = back;
    s.any = !back && !signed_only();
    s.pct = 0;
    strlcpy(s.version, latest, sizeof(s.version));
    set_phase(KB_OTA_DOWNLOAD, NULL);
    ESP_LOGI(TAG, "Downloading version %s", latest);
    if (!url || xTaskCreate(download_task, "kb_ota_dl", 8192, url, 4, NULL) != pdPASS) {
        free(url);
        s.busy = false;
        set_phase(KB_OTA_IDLE, NULL);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
