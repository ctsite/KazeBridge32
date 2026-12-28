// SPDX-License-Identifier: GPL-3.0-or-later
//
// Who is asked, and what leaves the bridge: the real kb_usage.c with
// records, a clock and a relay made up here. Nothing may be sent without a
// yes to the question this version asks (docs/usage-statistics.md).

// Its timer's interval has the name of the harness's macro, which comes after.
#include "../../components/kb_usage/src/kb_usage.c"
static const int64_t STEP = CHECK;
#undef CHECK

#include "check.h"

#define HOST "stats.example"
#define OLD_ID "1804289383.846930886"

// ---- The bridge --------------------------------------------------------------

static struct {
    char key[16], value[64];
} g_rec[16];
static const char *g_fail; // storing this key fails
static int64_t g_us;
static int g_sent;         // reports that reached the relay
static char g_body[USAGE_BODY_MAX + 1];
static const char *g_post;
static int g_restarts;     // planned ones counted since the last clear
static uint32_t g_random = 1000;
static const char *g_version = "1.0.3";
static kb_unit_info_t g_units[4];
static int g_n_units;

static int slot(const char *key)
{
    for (int i = 0; i < 16; i++) {
        if (strcmp(g_rec[i].key, key) == 0) {
            return i;
        }
    }
    return -1;
}

static const char *rec(const char *key)
{
    const int i = slot(key);
    return i < 0 ? NULL : g_rec[i].value;
}

esp_err_t kb_sys_set_str(const char *key, const char *value)
{
    if (g_fail && strcmp(g_fail, key) == 0) {
        return ESP_FAIL;
    }
    int i = slot(key);
    if (!value) {
        if (i >= 0) {
            memset(&g_rec[i], 0, sizeof(g_rec[i]));
        }
        return ESP_OK;
    }
    i = i < 0 ? slot("") : i;
    CHECK(strlen(key) <= 15 && strlen(value) < sizeof(g_rec[i].value));
    snprintf(g_rec[i].key, sizeof(g_rec[i].key), "%s", key);
    snprintf(g_rec[i].value, sizeof(g_rec[i].value), "%s", value);
    return ESP_OK;
}

bool kb_sys_get_str(const char *key, char *out, size_t len)
{
    const char *v = rec(key);
    if (!v || strlen(v) >= len) {
        return false;
    }
    strcpy(out, v);
    return true;
}

void kb_sys_restarts(kb_restarts_t *out)
{
    memset(out, 0, sizeof(*out));
    out->n[KB_RESTART_PLANNED] = (uint16_t)g_restarts;
}

void kb_sys_restarts_clear(void) { g_restarts = 0; }

int64_t esp_timer_get_time(void) { return g_us; }
esp_err_t esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *out) { *out = NULL; return ESP_OK; }
esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t us) { return ESP_OK; }
esp_err_t esp_timer_stop(esp_timer_handle_t t) { return ESP_OK; }
uint32_t esp_random(void) { return ++g_random; }
size_t heap_caps_get_free_size(unsigned caps) { return 200 * 1024; }
size_t heap_caps_get_largest_free_block(unsigned caps) { return 100 * 1024; }

static int g_mutex;
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &g_mutex; }
int xSemaphoreTake(SemaphoreHandle_t m, unsigned ticks) { CHECK(*m == 0); *m = 1; return pdTRUE; }
int xSemaphoreGive(SemaphoreHandle_t m) { *m = 0; return pdTRUE; }
int xTaskCreate(TaskFunction_t fn, const char *name, unsigned stack, void *arg, unsigned prio, void *out)
{
    fn(arg);
    return pdPASS;
}
void vTaskDelete(void *task) {}
void vTaskDelay(unsigned ticks) {}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *cfg)
{
    CHECK_STR(cfg->url, KB_CFG_USAGE_URL);
    return (esp_http_client_handle_t)&g_body;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *k, const char *v) { return ESP_OK; }
esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t c, const char *d, int len) { g_post = d; return ESP_OK; }
esp_err_t esp_http_client_perform(esp_http_client_handle_t c)
{
    snprintf(g_body, sizeof(g_body), "%s", g_post);
    g_sent++;
    return ESP_OK;
}
int esp_http_client_get_status_code(esp_http_client_handle_t c) { return 204; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c) { return ESP_OK; }

const char *kb_ota_build_name(void) { return "esp32s3"; }
const char *kb_ota_version(void) { return g_version; }
const char *kb_ota_channel(void) { return "stable"; }
int kb_ota_official(void) { return 1; }
bool kb_ota_on_trial(void) { return false; }
bool kb_ota_busy(void) { return false; }
bool kb_net_connected(void) { return true; }
kb_mqtt_state_t kb_mqtt_state(void) { return KB_MQTT_OFF; }
const char *kb_platform_chosen(void) { return "homekit"; }
const kb_platform_t *kb_platform_active(void) { return NULL; }
kb_edition_t kb_core_edition(void) { return KB_EDITION_FULL; }
bool kb_core_has_psram(void) { return true; }
bool kb_core_clock_synced(void) { return true; }
bool kb_core_tls_acquire(uint32_t timeout_ms) { return true; }
void kb_core_tls_release(void) {}
int kb_core_unit_count(void) { return g_n_units; }
bool kb_core_unit_get(int i, kb_unit_info_t *out) { *out = g_units[i]; return true; }
const kb_integration_t *kb_core_integration_find(const char *id)
{
    static const kb_integration_t sure = {.id = "daikin"}, unsure = {.id = "melectw", .model_unsure = true};
    return strcmp(id, "melectw") == 0 ? &unsure : strcmp(id, "daikin") == 0 ? &sure : NULL;
}

// ---- Steps -------------------------------------------------------------------

// A restart: what is in RAM is gone, the records stay.
static void boot(void)
{
    memset(&s, 0, sizeof(s));
    s.sent_uptime_s = -1;
    s_available = UNKNOWN;
    s_task = false;
    g_us = 0;
    g_mutex = 0;
    g_fail = NULL;
    kb_usage_start();
}

static void wipe(void)
{
    memset(g_rec, 0, sizeof(g_rec));
    g_sent = g_restarts = 0;
    g_body[0] = '\0';
}

// Two days of the timer; how many reports that sent.
static int two_days(void)
{
    const int before = g_sent;
    for (int i = 0; i < 2 * 24 * 4; i++) {
        g_us += STEP;
        on_timer(NULL);
    }
    return g_sent - before;
}

// What the page gets: {"share":..,"seen":..[,"again":true]}.
static void check_info(int line, const char *want)
{
    cJSON *o = kb_usage_info_json();
    char *text = cJSON_PrintUnformatted(o);
    if (strcmp(text, want) != 0) {
        fprintf(stderr, "from line %d:\n", line);
    }
    CHECK_STR(text, want);
    free(text);
    cJSON_Delete(o);
}
#define INFO(want) check_info(__LINE__, want)

#define ASKED "{\"share\":null,\"seen\":false}"
#define ASKED_AGAIN "{\"share\":null,\"seen\":false,\"again\":true}"

static void has(const char *key, const char *value)
{
    char v[64];
    snprintf(v, sizeof(v), "\"%s\":\"%s\"", key, value);
    if (!strstr(g_body, v)) {
        fprintf(stderr, "no %s in %s\n", v, g_body);
    }
    CHECK(strstr(g_body, v) != NULL);
}

// The records as 1.0.0 to 1.0.2 leave them after a yes.
static void old_yes(void)
{
    wipe();
    kb_sys_set_str("use_share", "1");
    kb_sys_set_str("use_seen", "1");
    kb_sys_set_str("use_host", HOST);
    kb_sys_set_str("use_id", OLD_ID);
    kb_sys_set_str("use_at", "1700000000");
    kb_sys_set_str("use_fw", "1.0.2");
    g_restarts = 3;
}

static void old_no(void)
{
    wipe();
    kb_sys_set_str("use_share", "0");
    kb_sys_set_str("use_seen", "1");
}

// ---- Tests -------------------------------------------------------------------

static void test_new_bridge(void)
{
    wipe();
    boot();
    INFO(ASKED);
    CHECK_INT(two_days(), 0);
    CHECK_INT(kb_usage_set(-1, true), ESP_OK); // it opened by itself, and was closed
    boot();
    INFO("{\"share\":null,\"seen\":true}");
    CHECK_INT(two_days(), 0);

    CHECK_INT(kb_usage_set(1, false), ESP_OK);
    INFO("{\"share\":true,\"seen\":true}");
    CHECK(two_days() >= 2);
    has("id", rec("use_id"));
    boot();
    INFO("{\"share\":true,\"seen\":true}");
}

// Shown and closed on an earlier version: never answered, so nothing is
// said of an earlier answer.
static void test_never_answered(void)
{
    wipe();
    kb_sys_set_str("use_seen", "1");
    boot();
    INFO(ASKED);
    CHECK_INT(two_days(), 0);
}

static void test_yes_asked_again(void)
{
    old_yes();
    boot();
    INFO(ASKED_AGAIN);
    CHECK_INT(two_days(), 0);
    // What Is Sent has the number, for whoever wants the data deleted, and
    // no restarts: nobody agreed to telling them.
    cJSON *o = kb_usage_json();
    const cJSON *r = cJSON_GetObjectItem(o, "report");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(r, "id")), OLD_ID);
    CHECK_INT(cJSON_GetObjectItem(cJSON_GetObjectItem(r, "restarts"), "planned")->valueint, 0);
    cJSON_Delete(o);

    // Closed without an answer: still open, still silent, also after a restart.
    CHECK_INT(kb_usage_set(-1, true), ESP_OK);
    boot();
    INFO("{\"share\":null,\"seen\":true,\"again\":true}");
    CHECK_INT(two_days(), 0);
    // The version before finds its own answer untouched.
    CHECK_STR(rec("use_share"), "1");
    CHECK_STR(rec("use_id"), OLD_ID);
    CHECK_STR(rec("use_fw"), "1.0.2");

    // Yes: the same bridge, which was updated, and nothing from before.
    CHECK_INT(kb_usage_set(1, false), ESP_OK);
    INFO("{\"share\":true,\"seen\":true}");
    g_us += STEP;
    on_timer(NULL);
    CHECK_INT(g_sent, 1);
    has("report", "update");
    has("updated_from", "1.0.2");
    has("id", OLD_ID);
    CHECK(two_days() >= 2);
    has("report", "daily");
    CHECK(strstr(g_body, "\"planned\":0") != NULL);
    boot();
    INFO("{\"share\":true,\"seen\":true}");
}

static void test_yes_then_no(void)
{
    old_yes();
    boot();
    CHECK_INT(kb_usage_set(0, false), ESP_OK);
    INFO("{\"share\":false,\"seen\":true}");
    CHECK(!rec("use_id") && !rec("use_host") && !rec("use_at") && !rec("use_fw"));
    CHECK_INT(two_days(), 0);
    boot();
    INFO("{\"share\":false,\"seen\":true}");
    CHECK_INT(two_days(), 0);
}

static void test_no_asked_again(void)
{
    old_no();
    boot();
    INFO(ASKED_AGAIN);
    CHECK_INT(two_days(), 0);
    CHECK_INT(kb_usage_set(0, false), ESP_OK);
    boot();
    INFO("{\"share\":false,\"seen\":true}");
    CHECK_INT(two_days(), 0);

    old_no();
    boot();
    CHECK_INT(kb_usage_set(1, false), ESP_OK);
    CHECK(rec("use_id") && strcmp(rec("use_id"), OLD_ID) != 0);
    CHECK(two_days() >= 2);
}

// An answer given on an earlier version, after going back to it, is one to
// the earlier question.
static void test_after_going_back(void)
{
    old_yes();
    boot();
    kb_usage_set(1, false);
    kb_sys_set_str("use_share", "0"); // there: turned off
    kb_sys_set_str("use_id", NULL);
    kb_sys_set_str("use_host", NULL);
    boot();
    INFO("{\"share\":null,\"seen\":true,\"again\":true}");
    CHECK_INT(two_days(), 0);

    old_no();
    boot();
    kb_usage_set(0, false);
    kb_sys_set_str("use_share", "1"); // there: turned on
    kb_sys_set_str("use_id", OLD_ID);
    kb_sys_set_str("use_host", HOST);
    boot();
    INFO("{\"share\":null,\"seen\":true,\"again\":true}");
    CHECK_INT(two_days(), 0);
}

static void test_other_host(void)
{
    old_yes();
    kb_sys_set_str("use_host", "elsewhere.example");
    boot();
    INFO("{\"share\":false,\"seen\":false}");
    CHECK_INT(two_days(), 0);
    CHECK_STR(rec("use_id"), OLD_ID); // for the way back
}

// An answer that couldn't be stored is none.
static void test_storage(void)
{
    static const char *const keys[] = {"use_answer", "use_host", "use_id", "use_share"};
    for (int i = 0; i < 4; i++) {
        old_no();
        boot();
        g_fail = keys[i];
        CHECK(kb_usage_set(1, false) != ESP_OK);
        INFO(ASKED_AGAIN);
        CHECK_INT(two_days(), 0);
        boot();
        CHECK_INT(two_days(), 0);
    }
    old_yes();
    boot();
    g_fail = "use_answer";
    CHECK(kb_usage_set(1, false) != ESP_OK);
    INFO(ASKED_AGAIN);
    CHECK_INT(two_days(), 0);
    boot();
    INFO(ASKED_AGAIN);
}

static void unit(const char *integration, const char *model, const char *serial)
{
    kb_unit_info_t *u = &g_units[g_n_units++];
    memset(u, 0, sizeof(*u));
    snprintf(u->id, sizeof(u->id), "%s:a1b2c3d4%d", integration, g_n_units);
    snprintf(u->integration, sizeof(u->integration), "%s", integration);
    snprintf(u->model, sizeof(u->model), "%s", model);
    snprintf(u->serial, sizeof(u->serial), "%s", serial);
    snprintf(u->protocol, sizeof(u->protocol), "DSIOT");
    u->supported = true;
}

static void test_models(void)
{
    unit("daikin", "FTXM35X", "");
    unit("daikin", "K1234567", "K1234567"); // its serial number
    unit("melectw", "MSZ-GE25", "");         // perhaps not the model
    old_no();
    boot();
    kb_usage_set(1, false);
    g_us += STEP;
    on_timer(NULL);
    has("model", "FTXM35X");
    CHECK(strstr(g_body, "K1234567") == NULL);
    CHECK(strstr(g_body, "MSZ-GE25") == NULL);
    CHECK(strstr(g_body, "\"units\":3") != NULL);
    g_n_units = 0;
}

int main(void)
{
    test_new_bridge();
    test_never_answered();
    test_yes_asked_again();
    test_yes_then_no();
    test_no_asked_again();
    test_after_going_back();
    test_other_host();
    test_storage();
    test_models();
    return check_done();
}
