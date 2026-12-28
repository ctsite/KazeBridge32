// SPDX-License-Identifier: GPL-3.0-or-later
//
// The choice, the timer and the request. What a report holds and when one
// is due is in kb_usage_report.c.

#include "kb_usage.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_config_gen.h"
#include "kb_core.h"
#include "kb_integration.h"
#include "kb_mqtt.h"
#include "kb_net.h"
#include "kb_ota.h"
#include "kb_platform.h"
#include "kb_settings.h"
#include "kb_usage_report.h"

static const char *TAG = "cloud";

#define SECOND 1000000LL
// Soon after a start, but not with everything else, and not every bridge
// at the same moment after a power cut.
#define FIRST_CHECK (10 * 60 * SECOND)
#define CHECK (15 * 60 * SECOND)
#define AFTER_CHOICE (15 * SECOND)

// One TLS handshake with certificate checks runs on it, as in kb_ota_dl.
#define STACK 8192
// A report is worth less than anything else the bridge does, so it waits
// for this much free internal RAM: the 40 KB kb_core keeps free, the
// task's stack and the connection's 22 KB.
#define NEED_FREE (72 * 1024)
#define NEED_BLOCK (20 * 1024)
#define MEM_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

// System records, so they are in no backup and never reach another bridge.
#define K_SHARE "use_share" // "1", "0", or missing: not answered
#define K_ANSWER "use_answer" // which question that answers (usage_answer)
#define K_SEEN "use_seen" // the last question that opened by itself, by its number
#define K_HOST "use_host" // whom the yes was given to
#define K_ID "use_id"
#define K_AT "use_at"
#define K_FW "use_fw"

#define HAS_URL (sizeof(KB_CFG_USAGE_URL) > 1)

typedef enum { UNKNOWN = 0, NO, YES } available_t;
static _Atomic available_t s_available = HAS_URL ? UNKNOWN : NO;

// All three are set before s_available becomes YES.
static SemaphoreHandle_t s_lock;
static char s_version[USAGE_VERSION_LEN];
static bool s_official;
static esp_timer_handle_t s_timer;
static atomic_bool s_task; // a task of this component runs

// Under s_lock.
static struct {
    bool answered, share, seen;
    bool again;     // answered once, when a report told less: asked again
    bool elsewhere; // a yes is stored, but for another host than this build's
    char id[USAGE_ID_LEN]; // while `again`, the one of the earlier yes
    char sent_version[USAGE_VERSION_LEN];
    int64_t sent_at;
    int64_t sent_uptime_s;
    int64_t day; // what the next three are about
    int failures;
    bool refused;
    bool low_memory_logged;
} s = {.sent_uptime_s = -1};

static int64_t uptime_s(void)
{
    return esp_timer_get_time() / SECOND;
}

static int64_t clock_s(void)
{
    return kb_core_clock_synced() ? (int64_t)time(NULL) : 0;
}

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static void check_in(int64_t us)
{
    esp_timer_stop(s_timer);
    esp_timer_start_once(s_timer, (uint64_t)us);
}

// ---- The records -------------------------------------------------------------

static void store_sent_at(void)
{
    char v[24];
    snprintf(v, sizeof(v), "%lld", (long long)s.sent_at);
    kb_sys_set_str(K_AT, s.sent_at > 0 ? v : NULL);
}

static void forget(void)
{
    s.id[0] = s.sent_version[0] = '\0';
    s.sent_at = 0;
    s.sent_uptime_s = -1;
    s.failures = 0;
    s.refused = false;
    // Restarts count from the yes on: nothing from before it is ever told.
    kb_sys_restarts_clear();
    kb_sys_set_str(K_HOST, NULL);
    kb_sys_set_str(K_ID, NULL);
    kb_sys_set_str(K_AT, NULL);
    kb_sys_set_str(K_FW, NULL);
}

// Whether the stored yes was given to the host this build reports to. The
// record is read into just the room this host takes: a longer one is another.
static bool yes_is_for_us(void)
{
    char agreed[sizeof(KB_CFG_USAGE_URL)];
    return kb_sys_get_str(K_HOST, agreed, sizeof(agreed)) && usage_covers(agreed, KB_CFG_USAGE_URL);
}

static void load(void)
{
    char v[24] = "", answer[USAGE_ANSWER_LEN];
    s.answered = kb_sys_get_str(K_SHARE, v, sizeof(v)) && (v[0] == '0' || v[0] == '1');
    s.share = s.answered && v[0] == '1';
    s.seen = kb_sys_get_str(K_SEEN, v, sizeof(v)) && atoi(v) >= USAGE_QUESTION;
    if (!kb_sys_get_str(K_ID, s.id, sizeof(s.id))) {
        s.id[0] = '\0';
    }
    if (!s.share && s.id[0]) {
        forget(); // a change that power loss cut short
    }
    s.share = s.share && s.id[0];
    s.again = s.answered &&
              !(kb_sys_get_str(K_ANSWER, answer, sizeof(answer)) && usage_answered(answer, s.share ? s.id : ""));
    if (!s.share) {
        s.answered = s.answered && !s.again;
        return;
    }
    if (!yes_is_for_us()) {
        // Sharing is off here, and nobody is asked again. The records stay
        // for the way back to a build that reports to that host.
        s.elsewhere = true;
        s.share = s.again = false;
        s.id[0] = '\0';
        ESP_LOGI(TAG, "Usage statistics stay off: this version sends them to another address than the one agreed to");
        return;
    }
    if (kb_sys_get_str(K_AT, v, sizeof(v))) {
        s.sent_at = strtoll(v, NULL, 10);
    }
    if (!kb_sys_get_str(K_FW, s.sent_version, sizeof(s.sent_version))) {
        s.sent_version[0] = '\0';
    }
    if (s.again) {
        // The records stay for a way back to the version that asked before.
        s.answered = s.share = false;
        ESP_LOGI(TAG, "Usage statistics wait for a new answer: a report tells more than when it was given");
    }
}

// The clock came after a report did: its time is known now.
static void date_last_report(void)
{
    const int64_t now = clock_s();
    if (s.sent_at == 0 && s.sent_uptime_s >= 0 && now > 0) {
        s.sent_at = now - (uptime_s() - s.sent_uptime_s);
        store_sent_at();
    }
}

// ---- The report --------------------------------------------------------------

// The build as releases name it. A build of one's own may carry any name
// (KB_OTA_BUILD), which could say whose it is: the chip has to do for those.
static const char *build(void)
{
    const char *name = kb_ota_build_name();
    return strcmp(name, CONFIG_IDF_TARGET "-4mb") == 0 ? name : CONFIG_IDF_TARGET;
}

static cJSON *report(usage_kind_t kind, bool shared, const char *id, const char *updated_from, int *units, int *brands)
{
    usage_report_t *r = calloc(1, sizeof(*r));
    kb_unit_info_t *u = malloc(sizeof(*u));
    cJSON *o = NULL;
    if (r && u) {
        const kb_platform_t *p = kb_platform_active();
        r->id = id;
        r->firmware = s_version;
        r->official = s_official;
        r->updated_from = updated_from;
        r->build = build();
        r->channel = kb_ota_channel();
        r->edition = kb_core_edition() == KB_EDITION_FULL ? "full" : "reduced";
        r->platform = kb_platform_chosen();
        r->psram = kb_core_has_psram();
        r->paired = p && p->controllers && p->controllers() > 0;
        r->mqtt = kb_mqtt_state() != KB_MQTT_OFF;
        r->uptime_s = uptime_s();
        if (shared) { // without a yes there is nothing to tell yet
            kb_sys_restarts(&r->restarts);
        }
        const int n = kb_core_unit_count();
        for (int i = 0; i < n; i++) {
            if (kb_core_unit_get(i, u) && u->supported) {
                const kb_integration_t *in = kb_core_integration_find(u->integration);
                char model[USAGE_MODEL_LEN];
                usage_model(in && !in->model_unsure ? u->model : "", u->serial, u->id, model);
                usage_add_unit(r, u->integration, kb_kind_name(u->kind), u->protocol, model, u->cloud);
            }
        }
        o = usage_report_json(r, kind);
        // Sorted by brand now.
        *units = *brands = 0;
        for (int i = 0; i < r->n_groups; i++) {
            *units += r->groups[i].units;
            *brands += i == 0 || strcmp(r->groups[i].brand, r->groups[i - 1].brand) != 0;
        }
    }
    free(u);
    free(r);
    return o;
}

// ---- Sending -----------------------------------------------------------------

static usage_kind_t due(void)
{
    date_last_report();
    const int64_t now = clock_s(), up = uptime_s(), day = usage_day(now, up);
    if (day != s.day) {
        s.day = day;
        s.failures = 0;
        s.refused = false;
        s.low_memory_logged = false;
    }
    const usage_when_t w = {
        .share = s.share,
        .ready = kb_net_connected() && !kb_ota_on_trial() && !kb_ota_busy(),
        .version = s_version,
        .sent_version = s.sent_version,
        .sent_at = s.sent_at,
        .sent_uptime_s = s.sent_uptime_s,
        .now = now,
        .uptime_s = up,
        .failures = s.failures,
        .refused = s.refused,
    };
    return usage_due(&w);
}

static bool still_shared(const char *id)
{
    lock();
    const bool yes = s.share && strcmp(s.id, id) == 0;
    unlock();
    return yes;
}

static esp_err_t post(const char *body, const char *id, int *status)
{
    const bool tls = strncasecmp(KB_CFG_USAGE_URL, "https://", 8) == 0;
    if (tls && !kb_core_tls_acquire(5000)) {
        return ESP_ERR_NOT_FINISHED; // others need it more; no failure
    }
    const esp_http_client_config_t cfg = {
        .url = KB_CFG_USAGE_URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .buffer_size = 1024,
        .disable_auto_redirect = true,
        .user_agent = "KazeBridge32",
        .crt_bundle_attach = tls ? esp_crt_bundle_attach : NULL,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    esp_err_t err = c ? ESP_OK : ESP_ERR_NO_MEM;
    if (c) {
        esp_http_client_set_header(c, "Content-Type", "application/json");
        esp_http_client_set_post_field(c, body, (int)strlen(body));
        // Sharing may have been turned off since the report was made.
        err = still_shared(id) ? esp_http_client_perform(c) : ESP_ERR_NOT_FINISHED;
        *status = err == ESP_OK ? esp_http_client_get_status_code(c) : 0;
        esp_http_client_cleanup(c);
    }
    if (tls) {
        kb_core_tls_release();
    }
    return err;
}

static void send_report(void)
{
    char id[USAGE_ID_LEN], from[USAGE_VERSION_LEN];
    lock();
    const usage_kind_t kind = due();
    strlcpy(id, s.id, sizeof(id));
    strlcpy(from, s.sent_version, sizeof(from));
    unlock();
    if (kind == USAGE_NONE) {
        return;
    }
    int units = 0, brands = 0, status = 0;
    cJSON *o = report(kind, true, id, from, &units, &brands);
    char *body = o ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    const esp_err_t err = body ? post(body, id, &status) : ESP_ERR_NO_MEM;
    free(body);
    if (err == ESP_ERR_NOT_FINISHED || err == ESP_ERR_NO_MEM) {
        return;
    }
    const usage_result_t result = usage_result(status);

    lock();
    if (!s.share || strcmp(s.id, id) != 0) {
        unlock();
        return; // turned off meanwhile: there is nothing left to note
    }
    if (result == USAGE_SENT) {
        strlcpy(s.sent_version, s_version, sizeof(s.sent_version));
        kb_sys_set_str(K_FW, s.sent_version);
        if (kind != USAGE_UPDATE) {
            s.sent_uptime_s = uptime_s();
            s.sent_at = clock_s();
            store_sent_at();
            // Told. They change only at a start, so none got lost meanwhile.
            kb_sys_restarts_clear();
        }
    } else if (result == USAGE_REFUSED) {
        s.refused = true;
    } else {
        s.failures++;
    }
    unlock();

    if (result == USAGE_SENT && kind == USAGE_UPDATE) {
        ESP_LOGI(TAG, "Usage statistics sent (updated from %s)", from);
    } else if (result == USAGE_SENT) {
        ESP_LOGI(TAG, "Usage statistics sent (%d devices, %d brands)", units, brands);
    } else if (status) {
        ESP_LOGW(TAG, "Usage statistics not sent: HTTP %d", status);
    } else {
        ESP_LOGW(TAG, "Usage statistics not sent: no connection (%s)", esp_err_to_name(err));
    }
}

static void send_task(void *arg)
{
    (void)arg;
    send_report();
    s_task = false;
    vTaskDelete(NULL);
}

// ---- Whose image this is --------------------------------------------------------

// Every build asks and reports; the report says whether the project signed it.
// That takes reading the whole image, so it has a task of its own.
static void image_task(void *arg)
{
    (void)arg;
    int official = -1;
    for (int i = 0; i < 6 && official < 0; i++) {
        if (i) {
            vTaskDelay(pdMS_TO_TICKS(10000));
        }
        official = kb_ota_official();
    }
    if (official >= 0) {
        s_official = official;
        load();
        s_available = YES;
        check_in(FIRST_CHECK + (int64_t)(esp_random() % 600) * SECOND);
    } else {
        check_in(CHECK); // no memory to check it: later
    }
    s_task = false;
    vTaskDelete(NULL);
}

static void run(TaskFunction_t fn, const char *name)
{
    if (!atomic_exchange(&s_task, true) && xTaskCreate(fn, name, STACK, NULL, 1, NULL) != pdPASS) {
        s_task = false;
    }
}

// On the timer's task, so it only decides.
static void on_timer(void *arg)
{
    (void)arg;
    check_in(CHECK); // first, so that a choice made meanwhile can bring it forward
    if (s_available == UNKNOWN) {
        run(image_task, "kb_usage");
        return;
    }
    if (xSemaphoreTake(s_lock, 0) != pdTRUE) {
        return;
    }
    bool go = due() != USAGE_NONE;
    if (go && (heap_caps_get_free_size(MEM_CAPS) < NEED_FREE || heap_caps_get_largest_free_block(MEM_CAPS) < NEED_BLOCK)) {
        go = false;
        if (!s.low_memory_logged) {
            s.low_memory_logged = true;
            ESP_LOGI(TAG, "Usage statistics wait for more free memory");
        }
    }
    unlock();
    if (go) {
        run(send_task, "kb_usage");
    }
}

void kb_usage_start(void)
{
    if (!HAS_URL) {
        return;
    }
    const esp_timer_create_args_t t = {.callback = on_timer, .name = "kb_usage"};
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock || esp_timer_create(&t, &s_timer) != ESP_OK) {
        s_available = NO;
        return;
    }
    usage_version(kb_ota_version(), s_version);
    run(image_task, "kb_usage");
    if (!s_task) {
        check_in(CHECK);
    }
}

// ---- The page ------------------------------------------------------------------

static void add_choice(cJSON *o)
{
    if (s.answered) {
        cJSON_AddBoolToObject(o, "share", s.share);
    } else {
        cJSON_AddNullToObject(o, "share");
    }
    cJSON_AddBoolToObject(o, "seen", s.seen);
    if (s.again) {
        cJSON_AddBoolToObject(o, "again", true);
    }
}

cJSON *kb_usage_info_json(void)
{
    if (s_available == NO) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    if (s_available != YES) {
        cJSON_AddBoolToObject(o, "ready", false);
        return o;
    }
    lock();
    add_choice(o);
    unlock();
    return o;
}

cJSON *kb_usage_json(void)
{
    if (s_available != YES) {
        return NULL;
    }
    char id[USAGE_ID_LEN], host[64];
    int units, brands;
    cJSON *o = cJSON_CreateObject();
    lock();
    date_last_report();
    add_choice(o);
    strlcpy(id, s.id, sizeof(id));
    const int64_t sent_at = s.sent_at;
    const bool shared = s.share;
    unlock();
    usage_host(KB_CFG_USAGE_URL, host, sizeof(host));
    cJSON_AddStringToObject(o, "host", host);
    if (sent_at > 0) {
        cJSON_AddNumberToObject(o, "last_sent", (double)sent_at);
    } else {
        cJSON_AddNullToObject(o, "last_sent");
    }
    cJSON_AddItemToObject(o, "report", report(USAGE_DAILY, shared, id, NULL, &units, &brands));
    return o;
}

esp_err_t kb_usage_set(int share, bool seen)
{
    if (s_available != YES) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    esp_err_t err = ESP_OK;
    bool turned = false;
    char answer[USAGE_ANSWER_LEN];
    lock();
    if (share == 1 && !s.share && s.id[0]) {
        // Asked again, and yes again: the same bridge goes on with its number.
        // What happened while the question was open isn't told.
        usage_answer(s.id, answer);
        err = kb_sys_set_str(K_ANSWER, answer);
        if (err == ESP_OK) {
            kb_sys_restarts_clear();
            s.answered = s.share = turned = true;
            s.again = false;
        }
    } else if (share == 1 && !s.share) {
        char id[USAGE_ID_LEN], host[sizeof(KB_CFG_USAGE_URL)];
        usage_make_id(esp_random(), esp_random(), id);
        usage_host(KB_CFG_USAGE_URL, host, sizeof(host));
        usage_answer(id, answer);
        forget();
        // These three first: a choice without them doesn't count (load).
        err = kb_sys_set_str(K_HOST, host);
        if (err == ESP_OK) {
            err = kb_sys_set_str(K_ID, id);
        }
        if (err == ESP_OK) {
            err = kb_sys_set_str(K_ANSWER, answer);
        }
        if (err == ESP_OK) {
            err = kb_sys_set_str(K_SHARE, "1");
        }
        if (err == ESP_OK) {
            strlcpy(s.id, id, sizeof(s.id));
            s.answered = s.share = turned = true;
            s.again = s.elsewhere = false;
        }
    } else if (share == 0 && (s.share || s.elsewhere || !s.answered)) {
        err = kb_sys_set_str(K_SHARE, "0");
        if (err == ESP_OK) {
            turned = s.share || s.id[0];
            s.answered = true;
            s.share = s.again = s.elsewhere = false;
            forget();
            usage_answer("", answer);
            err = kb_sys_set_str(K_ANSWER, answer);
        }
    }
    if (err == ESP_OK && (seen || share >= 0) && !s.seen) {
        char v[12];
        snprintf(v, sizeof(v), "%d", USAGE_QUESTION);
        err = kb_sys_set_str(K_SEEN, v);
        s.seen = err == ESP_OK;
    }
    const bool on = s.share;
    unlock();
    if (turned) {
        ESP_LOGI(TAG, "Usage statistics turned %s", on ? "on" : "off");
        if (on) {
            check_in(AFTER_CHOICE);
        }
    }
    return err;
}
