// SPDX-License-Identifier: GPL-3.0-or-later
//
// Which platform starts, and what is stored for it: the real kb_platform.c
// over a settings document kept here. A choice must mean the same after a
// restart, and something sensible to 1.0.3, which knows no `off`.

#include "../../components/kb_core/src/kb_platform.c"

#include <stdlib.h>

#include "check.h"

// ---- The settings ------------------------------------------------------------

static cJSON *g_plat;
static int g_saves, g_fail_at; // the save with this number fails

bool kb_settings_get_str(const char *key, const char *field, char *out, size_t len)
{
    const char *v = strcmp(key, "plat") == 0 ? kb_json_str(g_plat, field, NULL) : NULL;
    if (v) {
        strlcpy(out, v, len);
    }
    return v != NULL;
}

esp_err_t kb_settings_set_str(const char *key, const char *field, const char *value)
{
    CHECK_STR(key, "plat");
    if (++g_saves == g_fail_at) {
        return ESP_FAIL;
    }
    kb_json_set_str(g_plat, field, value);
    return ESP_OK;
}

// ---- The platforms -----------------------------------------------------------

static int g_started;
static esp_err_t start_homekit(void)
{
    g_started |= 1;
    return ESP_OK;
}
static esp_err_t start_matter(void)
{
    g_started |= 2;
    return ESP_OK;
}
static const kb_platform_t s_hk = {.id = "homekit", .start = start_homekit};
static const kb_platform_t s_mt = {.id = "matter", .start = start_matter};

// A restart: only the document stays.
static void boot(bool matter)
{
    s_count = 0;
    s_active = NULL;
    s_loaded = false;
    memset(s_chosen, 0, sizeof(s_chosen));
    memset(s_off, 0, sizeof(s_off));
    g_started = g_saves = g_fail_at = 0;
    kb_platform_register(&s_hk);
    if (matter) {
        kb_platform_register(&s_mt);
    }
}

static void with(const char *json, bool matter)
{
    cJSON_Delete(g_plat);
    g_plat = cJSON_Parse(json);
    boot(matter);
}

static void stored(const char *json)
{
    char *s = cJSON_PrintUnformatted(g_plat);
    CHECK_STR(s, json);
    free(s);
}

// What 1.0.3 makes of the document: the platform it starts, or "".
static const char *old_version(void)
{
    const char *p = kb_json_str(g_plat, "platform", "");
    return strcmp(p, "homekit") == 0 || strcmp(p, "matter") == 0 ? p : "";
}

static void test_off_and_on(void)
{
    with("{\"next_aid\":7,\"platform\":\"homekit\"}", true);
    CHECK_STR(kb_platform_choice(), "homekit");
    CHECK(!kb_platform_off());

    CHECK_INT(kb_platform_choose(KB_PLATFORM_OFF), ESP_OK);
    for (int k = 0; k < 2; k++) { // now, and after a restart
        CHECK(kb_platform_off());
        CHECK(kb_platform_stored());
        CHECK(kb_platform_chosen() == NULL);
        CHECK_STR(kb_platform_choice(), "off");
        CHECK(kb_platform_start() != ESP_OK);
        CHECK(kb_platform_active() == NULL);
        CHECK_INT(g_started, 0);
        boot(true);
    }
    // The rest of the document stays, and 1.0.3 starts what ran before.
    stored("{\"next_aid\":7,\"platform\":\"homekit\",\"off\":\"homekit\"}");
    CHECK_STR(old_version(), "homekit");
    // Asked for again: nothing to write.
    CHECK_INT(kb_platform_choose(KB_PLATFORM_OFF), ESP_OK);
    CHECK_INT(g_saves, 0);

    // On again, the same or the other one.
    CHECK_INT(kb_platform_choose("homekit"), ESP_OK);
    stored("{\"next_aid\":7,\"platform\":\"homekit\"}");
    boot(true);
    CHECK_INT(kb_platform_start(), ESP_OK);
    CHECK_INT(g_started, 1);
    kb_platform_choose(KB_PLATFORM_OFF);
    CHECK_INT(kb_platform_choose("matter"), ESP_OK);
    stored("{\"next_aid\":7,\"platform\":\"matter\"}");
    boot(true);
    CHECK_INT(kb_platform_start(), ESP_OK);
    CHECK_INT(g_started, 2);
    CHECK_INT(kb_platform_choose("nonsense"), ESP_ERR_NOT_SUPPORTED);
    CHECK_STR(kb_platform_choice(), "matter");
}

// Off picked in a first setup, before any platform was.
static void test_off_first(void)
{
    with("{\"next_aid\":2}", true);
    CHECK(kb_platform_choice() == NULL);
    CHECK(!kb_platform_off());
    CHECK(!kb_platform_stored());
    CHECK_INT(kb_platform_choose(KB_PLATFORM_OFF), ESP_OK);
    boot(true);
    CHECK_STR(kb_platform_choice(), "off");
    // 1.0.3 has a platform to show, and so a way to change it.
    CHECK_STR(old_version(), "homekit");
}

// An image with HomeKit only has it chosen from the start, until it is off.
static void test_one_platform(void)
{
    with("{\"next_aid\":2}", false);
    CHECK_STR(kb_platform_choice(), "homekit");
    CHECK(!kb_platform_stored());
    CHECK_INT(kb_platform_choose(KB_PLATFORM_OFF), ESP_OK);
    boot(false);
    CHECK(kb_platform_off());
    CHECK(kb_platform_chosen() == NULL);
    CHECK_INT(kb_platform_choose("homekit"), ESP_OK);
    boot(false);
    CHECK_STR(kb_platform_chosen(), "homekit");
    CHECK(kb_platform_stored());
    // Matter, chosen on another build and turned off there, stays off here.
    with("{\"platform\":\"matter\",\"off\":\"matter\"}", false);
    CHECK_STR(kb_platform_choice(), "off");
}

// Somebody goes back to 1.0.3, which starts HomeKit, and picks Matter
// there: it saves its own field and keeps ours. That choice counts.
static void test_chosen_on_an_older_version(void)
{
    with("{\"platform\":\"homekit\",\"off\":\"homekit\"}", true);
    CHECK(kb_platform_off());
    kb_json_set_str(g_plat, "platform", "matter");
    boot(true);
    CHECK(!kb_platform_off());
    CHECK_STR(kb_platform_choice(), "matter");
    // Turned off from there, and what is left of the first time is gone.
    CHECK_INT(kb_platform_choose(KB_PLATFORM_OFF), ESP_OK);
    stored("{\"platform\":\"matter\",\"off\":\"matter\"}");
    // Back on HomeKit, it doesn't count for off from an earlier time.
    with("{\"platform\":\"matter\",\"off\":\"homekit\"}", true);
    CHECK_INT(kb_platform_choose("homekit"), ESP_OK);
    boot(true);
    CHECK_STR(kb_platform_choice(), "homekit");
}

// Flash that can't be written, or a power cut, between the two fields.
static void test_half_saved(void)
{
    with("{\"platform\":\"homekit\",\"off\":\"homekit\"}", true);
    g_fail_at = 1;
    CHECK(kb_platform_choose("matter") != ESP_OK);
    CHECK_STR(kb_platform_choice(), "off");
    g_saves = 0;
    g_fail_at = 2;
    CHECK(kb_platform_choose("matter") != ESP_OK);
    CHECK_STR(kb_platform_choice(), "homekit");
    boot(true);
    CHECK_STR(kb_platform_choice(), "homekit");
    with("{}", true);
    g_fail_at = 2;
    CHECK(kb_platform_choose(KB_PLATFORM_OFF) != ESP_OK);
    CHECK_STR(kb_platform_choice(), "homekit");
    boot(true);
    CHECK_STR(kb_platform_choice(), "homekit");
}

int main(void)
{
    test_off_and_on();
    test_off_first();
    test_one_platform();
    test_chosen_on_an_older_version();
    test_half_saved();
    cJSON_Delete(g_plat);
    return check_done();
}
