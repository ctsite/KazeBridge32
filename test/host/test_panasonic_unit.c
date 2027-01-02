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

static uint32_t g_net_ups = 1;

uint32_t kb_core_network_ups(void)
{
    return g_net_ups;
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

// Poll until one counts as an error; no longer than an hour.
static esp_err_t until_error(void)
{
    esp_err_t e;
    int64_t t = stub_now_us;
    do {
        e = poll();
    } while ((e == ESP_OK || e == KB_POLL_SKIPPED) && stub_now_us - t < 60 * MINUTE);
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

    // The cloud being out at that moment isn't an error.
    modules[0].lose = 2;
    g_cloud = ESP_ERR_NOT_FOUND;
    CHECK_INT(poll(), KB_POLL_SKIPPED);
    for (int i = 0; i < 12; i++) {
        CHECK_INT(poll(), ESP_OK);
    }
    CHECK_STR(g_error, "");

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

// A module that goes silent when it is asked too often, and answers again
// after a rest: the unit finds a pace it copes with, and stays with it.
static void test_tiring_module(void)
{
    start(IP_A);
    modules[0].copes = 3;
    int64_t t = stub_now_us;
    while (stub_now_us - t < 60 * MINUTE) {
        CHECK_INT(poll(), ESP_OK);
    }
    CHECK(modules[0].silences >= 1 && modules[0].silences <= 2);
    int before = modules[0].silences;
    g_cloud_reads = 0;
    t = stub_now_us;
    while (stub_now_us - t < 24 * 60 * MINUTE) {
        CHECK_INT(poll(), ESP_OK);
        CHECK(!g_via_cloud);
    }
    CHECK_INT(modules[0].silences, before);
    CHECK_INT(g_cloud_reads, 0);

    // Nothing useful from it nor from the cloud: not asked sooner for that.
    modules[0].way = MOD_REFUSING;
    g_cloud = ESP_FAIL;
    CHECK_INT(poll(), KB_POLL_SKIPPED);
    CHECK_INT(g_poll_ms, 60000);
    CHECK(until_error() != ESP_OK);
    CHECK_INT(modules[0].silences, before);
    modules[0].way = MOD_FINE;
    g_cloud = ESP_OK;
    CHECK_INT(poll(), ESP_OK);

    // Its address changes: found again, and still asked gently.
    modules[0].ip = IP_B;
    for (int i = 0; i < 10; i++) {
        CHECK_INT(poll(), ESP_OK);
    }
    CHECK(!g_via_cloud);
    CHECK_STR(saved_ip(), IP_B);
    CHECK_INT(g_poll_ms, 60000);
    stop();
}

// A module that copes is asked every 20 s all day, also after it was away.
static void test_steady_module(void)
{
    start(IP_A);
    for (int day = 0; day < 2; day++) {
        modules[0].reads = 0;
        int64_t t = stub_now_us;
        while (stub_now_us - t < 24 * 60 * MINUTE) {
            CHECK_INT(poll(), ESP_OK);
            CHECK(!g_via_cloud);
        }
        CHECK(modules[0].reads > 4200);
        // Switched off at the wall for ten minutes.
        modules[0].ip = NULL;
        for (int i = 0; i < 10; i++) {
            CHECK_INT(poll(), ESP_OK);
        }
        modules[0].ip = IP_A;
        for (int i = 0; i < 10; i++) {
            CHECK_INT(poll(), ESP_OK);
        }
    }
    stop();
}

// The router restarts a few times: that is no module's fault.
static void test_network_away(void)
{
    start(IP_A);
    for (int i = 0; i < 6; i++) {
        for (int j = 0; j < 10; j++) {
            CHECK_INT(poll(), ESP_OK);
        }
        CHECK_INT(g_poll_ms, 20000);
        modules[0].ip = NULL;
        g_cloud = ESP_FAIL;
        for (int j = 0; j < 6; j++) {
            CHECK(poll() != ESP_OK);
        }
        g_net_ups++;
        modules[0].ip = IP_A;
        g_cloud = ESP_OK;
        for (int j = 0; j < 10; j++) {
            CHECK_INT(poll(), ESP_OK);
        }
    }
    stop();
}

// A module that takes four seconds to answer is no silent one.
static void test_slow_module(void)
{
    start(IP_A);
    modules[0].delay_ms = 4000;
    for (int i = 0; i < 100; i++) {
        CHECK_INT(poll(), ESP_OK);
        CHECK(!g_via_cloud);
    }
    CHECK_INT(g_poll_ms, 20000);
    stop();
}

// The module is silent and the cloud gives nothing: an error only when that
// lasts, and the unit is asked again soon meanwhile.
static void test_sure_of_an_error(void)
{
    for (int account = 0; account < 2; account++) {
        start(IP_A);
        g_account = account;
        CHECK_INT(poll(), ESP_OK);
        for (int round = 0; round < 3; round++) {
            modules[0].ip = NULL;
            g_cloud = ESP_FAIL;
            g_error[0] = '\0';
            s_state.power = true;
            CHECK_INT(poll(), KB_POLL_SKIPPED);
            CHECK(s_state.power);
            CHECK_STR(g_error, "");
            CHECK(g_poll_ms <= 20000);
            int64_t t = stub_now_us;
            CHECK_INT(until_error(), account ? ESP_FAIL : ESP_ERR_NOT_FOUND);
            // Asked less often after three minutes, so the poll that finds
            // five of them over can come a minute late.
            CHECK(stub_now_us - t >= 5 * MINUTE && stub_now_us - t <= 7 * MINUTE);
            CHECK(g_error[0]);
            for (int i = 0; i < 20; i++) {
                esp_err_t e = poll();
                CHECK(e != ESP_OK && e != KB_POLL_SKIPPED);
            }
            CHECK_INT(g_poll_ms, account ? 60000 : 20000);
            g_net_ups++; // the network was away, so the module isn't blamed
            modules[0].ip = IP_A;
            g_cloud = ESP_OK;
            for (int i = 0; i < 20; i++) {
                poll();
            }
            CHECK_INT(poll(), ESP_OK);
        }
        stop();
    }

    // Nothing is known yet after a start, so there is nothing to keep.
    start(IP_A);
    modules[0].ip = NULL;
    g_cloud = ESP_FAIL;
    CHECK_INT(poll(), ESP_FAIL);
    stop();

    // The cloud's limit: no request sooner because of it.
    start("");
    modules[0].ip = NULL;
    CHECK_INT(poll(), ESP_OK);
    g_cloud = ESP_ERR_NOT_FINISHED;
    for (int i = 0; i < 5; i++) {
        CHECK_INT(poll(), KB_POLL_SKIPPED);
        CHECK_INT(g_poll_ms, 60000);
    }
    CHECK_INT(poll(), ESP_ERR_TIMEOUT);
    CHECK_INT(g_poll_ms, 60000);
    stop();
}

// A module that leaves the network for two minutes now and then, which the
// cloud can't reach either meanwhile, or has no time for because it waits for
// another unit's module: never an error, and the state is kept.
static void test_short_absences(void)
{
    for (int busy = 0; busy < 2; busy++) {
        start(IP_A);
        CHECK_INT(poll(), ESP_OK);
        for (int round = 0; round < 6; round++) {
            modules[0].ip = NULL;
            g_cloud = busy ? ESP_ERR_NOT_FINISHED : ESP_FAIL;
            int skipped = 0;
            int64_t t = stub_now_us;
            while (stub_now_us - t < 2 * MINUTE) {
                CHECK_INT(poll(), KB_POLL_SKIPPED);
                CHECK_INT(g_poll_ms, 20000);
                skipped++;
            }
            CHECK(skipped >= 4);
            CHECK_STR(g_error, "");
            modules[0].ip = IP_A;
            g_cloud = ESP_OK;
            CHECK_INT(poll(), ESP_OK);
            t = stub_now_us;
            while (stub_now_us - t < 40 * MINUTE) {
                CHECK_INT(poll(), ESP_OK);
            }
            CHECK(!g_via_cloud);
        }
        CHECK_INT(g_poll_ms, 20000); // and it isn't taken for one that tires
        stop();
    }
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
    CHECK_INT(poll(), KB_POLL_SKIPPED);
    CHECK_INT(until_error(), ESP_ERR_INVALID_RESPONSE);
    CHECK_STR(g_error, "Cloud: the cloud reports none of the values; local: module not found on the network");
    g_cloud_empty = false;
    CHECK_INT(poll(), ESP_OK);
    stop();
}

int main(void)
{
    s_int = kb_int_panasonic();
    test_lost_answers();
    test_tiring_module();
    test_steady_module();
    test_network_away();
    test_slow_module();
    test_sure_of_an_error();
    test_short_absences();
    test_another_module();
    test_something_else();
    test_no_account();
    test_empty_cloud();
    return check_done();
}
