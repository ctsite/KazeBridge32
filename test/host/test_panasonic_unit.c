// SPDX-License-Identifier: GPL-3.0-or-later
//
// A unit and the address of its module, over days: the real driver and the
// real pn_lan.c, with made-up modules (panasonic_modules.c), a made-up cloud
// and a clock that the waiting moves (docs/panasonic-protocols.md).

#include <stdarg.h>
#include <stdlib.h>

#include "cJSON.h"
#include "check.h"
#include "esp_timer.h"
#include "kb_int_panasonic.h"
#include "panasonic_modules.h"
#include "pn_net.h"

#define MAC_A "00000000AB01"
#define MAC_B "00000000AB02"
#define IP_A "192.0.2.10"
#define IP_B "192.0.2.11"
#define MINUTE 60000000LL

int64_t stub_now_us = MINUTE;

// ---- kb_core and the cloud -----------------------------------------------------

static char g_error[256];
static uint32_t g_poll_ms;
static bool g_via_cloud, g_account;
static esp_err_t g_cloud;      // what the cloud's answer comes to
static bool g_cloud_empty;     // it answers, without a value
static int g_cloud_reads, g_cloud_writes;

const char *kb_unit_id(const kb_unit_t *u)
{
    (void)u;
    return "panasonic:00000000ab01";
}

void kb_unit_set_error(kb_unit_t *u, const char *fmt, ...)
{
    (void)u;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_error, sizeof(g_error), fmt, ap);
    va_end(ap);
}

void kb_unit_set_info(kb_unit_t *u, const char *host, const char *mac, const char *protocol, const char *fw,
                      const char *model)
{
    (void)u, (void)host, (void)mac, (void)protocol, (void)fw, (void)model;
}

esp_err_t kb_unit_save_cfg(kb_unit_t *u)
{
    (void)u;
    return ESP_OK;
}

void kb_unit_set_poll_interval(kb_unit_t *u, uint32_t ms)
{
    (void)u;
    g_poll_ms = ms;
}

void kb_unit_set_via_cloud(kb_unit_t *u, bool via_cloud)
{
    (void)u;
    g_via_cloud = via_cloud;
}

void pn_cloud_init(void)
{
}

bool pn_cloud_available(void)
{
    return g_account;
}

esp_err_t pn_cloud_sign_in(const char *user, const char *password, char *err, size_t err_len)
{
    (void)user, (void)password, (void)err, (void)err_len;
    return ESP_FAIL;
}

esp_err_t pn_cloud_devlist(pn_devlist_t *dl, uint32_t gate_ms, void (*meanwhile)(void *), void *arg, char *err,
                           size_t err_len)
{
    (void)dl, (void)gate_ms, (void)meanwhile, (void)arg, (void)err, (void)err_len;
    return ESP_FAIL;
}

esp_err_t pn_cloud_read(const char *gwid, const char *auth, const uint8_t *codes, int n, pn_status_t *st, bool poll,
                        char *err, size_t err_len)
{
    (void)gwid, (void)auth, (void)codes, (void)n, (void)poll;
    g_cloud_reads++;
    pn_status_clear(st);
    if (g_cloud != ESP_OK) {
        snprintf(err, err_len, "the cloud reports the device offline");
    } else if (!g_cloud_empty) {
        pn_status_set(st, 0x00, 1);
    }
    return g_cloud;
}

esp_err_t pn_cloud_write(const char *gwid, const char *auth, uint8_t code, uint16_t value, char *err, size_t err_len)
{
    (void)gwid, (void)auth, (void)code, (void)value, (void)err, (void)err_len;
    g_cloud_writes++;
    return ESP_OK;
}

void pn_cloud_start(void)
{
}

void pn_cloud_stop(void)
{
}

// ---- The unit ------------------------------------------------------------------

static const kb_integration_t *s_int;
static cJSON *s_cfg;
static void *s_drv;
static kb_state_t s_state;
static kb_caps_t s_caps;

// A ventilator of the account, with its module at `ip`, after a start; well
// after the last search, whose result may still be in pn_lan.c's table.
static void start(const char *ip)
{
    stub_now_us += 60 * MINUTE;
    memset(modules, 0, sizeof(modules));
    modules[0] = (module_t){.ip = IP_A, .mac = MAC_A, .power = 1};
    ssdp_searches = g_cloud_reads = g_cloud_writes = 0;
    g_account = true;
    g_cloud = ESP_OK;
    g_cloud_empty = false;
    g_error[0] = '\0';
    s_cfg = cJSON_Parse("{\"gwid\":\"" MAC_A "\",\"auth\":\"x\",\"type\":14}");
    cJSON_AddStringToObject(s_cfg, "ip", ip);
    kb_state_init(&s_state);
    kb_caps_init(&s_caps);
    CHECK_INT(s_int->open(NULL, s_cfg, &s_drv), ESP_OK);
}

static void stop(void)
{
    s_int->close(NULL, s_drv);
    cJSON_Delete(s_cfg);
}

static esp_err_t poll(void)
{
    esp_err_t e = s_int->poll(NULL, s_drv, &s_state, &s_caps);
    stub_now_us += (int64_t)g_poll_ms * 1000;
    return e;
}

static esp_err_t switch_off(void)
{
    kb_change_t c;
    kb_change_init(&c);
    c.mask = KB_CHG_POWER;
    c.power = false;
    return s_int->apply(NULL, s_drv, &s_state, &c);
}

static const char *saved_ip(void)
{
    return cJSON_GetStringValue(cJSON_GetObjectItem(s_cfg, "ip"));
}

// ---- Tests ---------------------------------------------------------------------

// One lost answer doesn't cost the local path, and a module that stays mute
// is asked less and less, never given up.
static void test_lost_answers(void)
{
    start(IP_A);
    CHECK_INT(poll(), ESP_OK);
    CHECK(!g_via_cloud);
    modules[0].lose = 1;
    CHECK_INT(poll(), ESP_OK);
    CHECK(!g_via_cloud); // asked again at once
    modules[0].lose = 2;
    CHECK_INT(poll(), ESP_OK);
    CHECK(g_via_cloud);
    CHECK_INT(poll(), ESP_OK);
    CHECK(!g_via_cloud); // and with the next poll
    CHECK_INT(ssdp_searches, 0);

    // The cloud being out at that moment isn't five minutes of errors.
    modules[0].lose = 2;
    g_cloud = ESP_ERR_NOT_FOUND;
    int failed = 0;
    for (int i = 0; i < 12; i++) {
        failed += poll() != ESP_OK;
    }
    CHECK_INT(failed, 1);
    CHECK_STR(g_error, "Cloud: the cloud reports the device offline; local: no answer from " IP_A);

    g_cloud = ESP_OK;
    modules[0].way = MOD_MUTE;
    modules[0].reads = 0;
    int64_t t = stub_now_us;
    while (stub_now_us - t < 60 * MINUTE) {
        CHECK_INT(poll(), ESP_OK);
    }
    CHECK(modules[0].reads >= 20 && modules[0].reads <= 32); // twice every five minutes
    modules[0].way = MOD_FINE;
    for (int i = 0; i < 6; i++) {
        poll();
    }
    CHECK(!g_via_cloud);
    stop();
}

// DHCP gave the address to another Panasonic module, which answers just as
// well: its state isn't this unit's, nor does it get this unit's commands.
static void test_another_module(void)
{
    // While the bridge was off: both have swapped addresses.
    start(IP_A);
    modules[0] = (module_t){.ip = IP_A, .mac = MAC_B, .power = 0};
    modules[1] = (module_t){.ip = IP_B, .mac = MAC_A, .power = 1};
    CHECK_INT(switch_off(), ESP_OK); // before the first poll
    CHECK_INT(modules[0].writes, 0);
    CHECK_INT(g_cloud_writes, 1);
    CHECK_INT(poll(), ESP_OK);
    CHECK(s_state.power && !g_via_cloud);
    CHECK_INT(modules[0].reads, 0);
    CHECK_STR(saved_ip(), IP_B);
    CHECK_INT(switch_off(), ESP_OK);
    CHECK_INT(modules[0].writes, 0);
    CHECK_INT(modules[1].writes, 1);

    // While it runs: noticed within five minutes.
    modules[0].mac = MAC_A;
    modules[0].power = 1;
    modules[1].mac = MAC_B;
    modules[1].power = 0;
    int64_t t = stub_now_us;
    do {
        CHECK_INT(poll(), ESP_OK);
    } while (!s_state.power && stub_now_us - t < 60 * MINUTE);
    CHECK(stub_now_us - t <= 6 * MINUTE);
    CHECK_STR(saved_ip(), IP_A);
    CHECK(!g_via_cloud);

    // Its own module is nowhere: the cloud, never the other one.
    modules[0].ip = NULL;
    modules[1].ip = IP_A;
    for (int i = 0; i < 20; i++) {
        poll();
    }
    modules[1].reads = modules[1].writes = 0;
    for (int i = 0; i < 200; i++) {
        CHECK_INT(poll(), ESP_OK);
        CHECK(g_via_cloud);
    }
    CHECK_INT(switch_off(), ESP_OK);
    CHECK_INT(modules[1].reads, 0);
    CHECK_INT(modules[1].writes, 0);
    stop();
}

// Something that is no module has the address: the unit's is looked for.
static void test_something_else(void)
{
    start(IP_A);
    CHECK_INT(poll(), ESP_OK);
    modules[0].way = MOD_WEB_PAGE;
    modules[0].mac = NULL;
    modules[1] = (module_t){.ip = IP_B, .mac = MAC_A, .power = 1};
    CHECK_INT(poll(), ESP_OK);
    CHECK(g_via_cloud);
    CHECK_INT(poll(), ESP_OK);
    CHECK(!g_via_cloud);
    CHECK_STR(saved_ip(), IP_B);
    stop();

    // The module itself answers like that for a while: it isn't searched
    // for, and used as soon as it is well.
    start(IP_A);
    CHECK_INT(poll(), ESP_OK);
    modules[0].way = MOD_WEB_PAGE;
    for (int i = 0; i < 100; i++) {
        CHECK_INT(poll(), ESP_OK);
        CHECK(g_via_cloud);
    }
    CHECK_INT(ssdp_searches, 0);
    modules[0].way = MOD_FINE;
    CHECK_INT(poll(), ESP_OK);
    CHECK(!g_via_cloud);
    stop();

    // So does a module that refuses the request.
    start(IP_A);
    modules[0].way = MOD_REFUSING;
    for (int i = 0; i < 100; i++) {
        CHECK_INT(poll(), ESP_OK);
        CHECK(g_via_cloud);
    }
    CHECK_INT(modules[0].reads, 100);
    CHECK_INT(ssdp_searches, 0);
    stop();
}

// Without an account the module is the only way, also for a command that
// comes before the first poll.
static void test_no_account(void)
{
    start(IP_A);
    g_account = false;
    CHECK_INT(switch_off(), ESP_OK);
    CHECK_INT(modules[0].writes, 1);
    CHECK_INT(poll(), ESP_OK);
    modules[0].ip = NULL;
    CHECK(poll() != ESP_OK);
    CHECK(switch_off() != ESP_OK);
    CHECK_INT(g_cloud_reads + g_cloud_writes, 0);
    stop();
}

// An answer of the cloud without any value is no reading.
static void test_empty_cloud(void)
{
    start("");
    modules[0].ip = NULL;
    CHECK_INT(poll(), ESP_OK);
    g_cloud_empty = true;
    CHECK(poll() != ESP_OK);
    CHECK_STR(g_error, "Cloud: the cloud reports none of the values; local: module not found on the network");
    g_cloud_empty = false;
    CHECK_INT(poll(), ESP_OK);
    stop();
}

int main(void)
{
    s_int = kb_int_panasonic();
    test_lost_answers();
    test_another_module();
    test_something_else();
    test_no_account();
    test_empty_cloud();
    return check_done();
}
