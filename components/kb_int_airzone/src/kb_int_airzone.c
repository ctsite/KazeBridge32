// SPDX-License-Identifier: GPL-3.0-or-later
//
// Discovery, and the devices behind the units: an Aidoo Pro has one zone, a
// zone system's web server up to 32 in each of its systems. All zones of a
// device share its connection, one request at a time, and each reading.
// Spec: docs/airzone-protocols.md.

#include "kb_int_airzone.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "az_http.h"
#include "az_proto.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_netif_ip_addr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "mdns.h"

#define UNIT_STACK 5120
#define GAP_MS 300               // between two requests to one device
#define POLL_MS 30000
#define FRESH_MS 25000           // a reading serves the device's other zones this long
#define SETTLE_MS 1500           // a reading this soon after a change may still be the old one
#define MAIN_ZONE_MS 3000        // how long a mode waits for the main zone to get it too
#define LEFT_MS 1500             // a target this soon after a mode that was left out belongs to that mode
#define CHECK_MS 45000           // a device is asked who it is at the first reading after this long,
#define CHECKED_MS 90000         // and a change goes out only this long after its answer
#define REQUEST_MS 10000
#define SEARCH_REQUEST_MS 3000
#define RETRY_MS 1000
#define MDNS_MS 2500
// The bridges of this family, printers and cameras answer the same question.
#define MDNS_MAX 64
#define MAX_HOSTS 16
#define MAX_TRIED_SYSTEMS 8      // asked one by one where a device doesn't list its systems
#define RELOCATE_AFTER_FAILS 3
#define RELOCATE_EVERY_MS (10 * 60 * 1000)

static const char *TAG = "poll";

typedef struct {
    char ip[KB_IP_LEN];
    uint16_t port;
    int64_t last_ms;             // when the last request ended
} az_link_t;

typedef struct az_dev {
    struct az_dev *next;
    int refs;                    // with s_lock
    char mac[AZ_MAC_LEN];
    SemaphoreHandle_t lock;      // a request, and everything below
    az_link_t link;
    bool checked;                // the device at this address has this MAC address
    int64_t checked_ms;          // as of then,
    uint32_t ups;                // and of this connection of the bridge to the network
    bool one_by_one;             // it doesn't take "every system"
    az_server_t server;
    az_system_t *systems;        // what it says about them, asked once
    int n_systems;
    bool described;
    az_zone_t *zones;            // the last reading, good while err is ESP_OK
    int n_zones;
    uint32_t seq;                // counts the readings, failed ones too; 0: none yet
    int64_t read_ms;             // when the last one began
    int64_t settled_ms;          // a change is still on its way until then: no reading before
    esp_err_t err;
    char why[KB_ERR_LEN];
    int fails;
    int64_t searched_ms;
} az_dev_t;

typedef struct az_unit {
    struct az_unit *next;
    kb_unit_t *unit;
    cJSON *cfg;
    az_dev_t *dev;
    uint8_t system;
    uint8_t zone;
    // The rest with the device's lock.
    uint32_t seen;               // the reading it was given last
    uint32_t look;               // what a person can set, as of then
    bool described;
    char error[AZ_TEXT_LEN];     // the zone's own error, logged when it changes
    // Only its own task: the last mode that was left out, and when.
    int64_t left_ms;
    int8_t left_mode;
} az_unit_t;

static SemaphoreHandle_t s_lock; // the two lists
static az_dev_t *s_devs;
static az_unit_t *s_units;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// ---- Requests ---------------------------------------------------------------------

// One request, once more when the device was busy with another client's: it
// then calls the request malformed, or closes the connection. An answer that
// is an error comes back as ESP_ERR_INVALID_ARG, its kind in `refused`.
static esp_err_t ask(az_link_t *l, const char *method, const char *path, const char *json, uint32_t timeout_ms,
                     cJSON **reply, az_refusal_t *refused, char *err, size_t len)
{
    esp_err_t e = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        int64_t wait = l->last_ms + (attempt ? RETRY_MS : GAP_MS) - now_ms();
        if (l->last_ms && wait > 0) {
            vTaskDelay(pdMS_TO_TICKS((uint32_t)wait) + 1);
        }
        *refused = AZ_REFUSED_NOT;
        e = az_http(l->ip, l->port, method, path, json, timeout_ms, reply, err, len);
        l->last_ms = now_ms();
        if (e == ESP_ERR_INVALID_RESPONSE) {
            continue;
        }
        if (e != ESP_OK) {
            return e;
        }
        char text[AZ_TEXT_LEN];
        *refused = az_refusal(*reply, text, sizeof(text));
        if (*refused == AZ_REFUSED_NOT) {
            return ESP_OK;
        }
        cJSON_Delete(*reply);
        *reply = NULL;
        snprintf(err, len, "%s", text);
        e = ESP_ERR_INVALID_ARG;
        if (*refused != AZ_REFUSED_BUSY) {
            break;
        }
    }
    return e;
}

static esp_err_t ask_server(az_link_t *l, uint32_t timeout_ms, az_server_t *s, char *err, size_t len)
{
    cJSON *reply;
    az_refusal_t refused;
    esp_err_t e = ask(l, "POST", "webserver", NULL, timeout_ms, &reply, &refused, err, len);
    if (e != ESP_OK) {
        return e;
    }
    bool ok = az_server_read(reply, s);
    cJSON_Delete(reply);
    if (!ok) {
        snprintf(err, len, "The device gives no MAC address");
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

// Add the zones of one answer to a list.
static esp_err_t ask_zones(az_link_t *l, int system, uint32_t timeout_ms, az_zone_t **zones, int *n,
                           az_refusal_t *refused, char *err, size_t len)
{
    char body[48];
    cJSON *reply;
    az_ask(body, sizeof(body), system, 0);
    esp_err_t e = ask(l, "POST", "hvac", body, timeout_ms, &reply, refused, err, len);
    if (e != ESP_OK) {
        return e;
    }
    int more = az_zones_read(reply, NULL, AZ_MAX_ZONES - *n);
    if (more < 0) {
        snprintf(err, len, "An answer without zones");
        e = ESP_ERR_INVALID_RESPONSE;
    } else if (more) {
        az_zone_t *z = realloc(*zones, sizeof(*z) * (size_t)(*n + more));
        if (z) {
            *zones = z;
            *n += az_zones_read(reply, z + *n, more);
        } else {
            snprintf(err, len, "Out of memory");
            e = ESP_ERR_NO_MEM;
        }
    }
    cJSON_Delete(reply);
    return e;
}

// Whether a device must be asked for one system after the other: it doesn't
// take system 0, or its answer would be too long.
static bool too_much(esp_err_t e, az_refusal_t refused)
{
    return e == ESP_ERR_INVALID_SIZE || (e == ESP_ERR_INVALID_ARG && refused == AZ_REFUSED_ID);
}

static esp_err_t ask_systems(az_link_t *l, int system, uint32_t timeout_ms, az_system_t **systems, int *n, char *err,
                             size_t len)
{
    char body[48];
    cJSON *reply;
    az_refusal_t refused;
    az_ask(body, sizeof(body), system, -1);
    esp_err_t e = ask(l, "POST", "hvac", body, timeout_ms, &reply, &refused, err, len);
    if (e != ESP_OK) {
        return e;
    }
    az_system_t *s = malloc(sizeof(*s) * AZ_MAX_ID);
    if (s) {
        *n = az_systems_read(reply, s, AZ_MAX_ID);
        az_system_t *cut = *n ? realloc(s, sizeof(*s) * (size_t)*n) : NULL;
        *systems = cut ? cut : s;
    } else {
        e = ESP_ERR_NO_MEM;
    }
    cJSON_Delete(reply);
    return e;
}

static const az_system_t *system_of(const az_system_t *s, int n, int system)
{
    for (int i = 0; i < n; i++) {
        if (s[i].system == system) {
            return &s[i];
        }
    }
    return NULL;
}

// ---- Finding devices ----------------------------------------------------------------

typedef char az_ip_t[16];

// The addresses of hosts named as Airzone names its devices: AZP and three
// letters for the make (Aidoo Pro), AZW5GR or AZWSWF (web servers), each with
// the end of the MAC address.
static int browse(uint32_t ms, az_ip_t *ips, int max)
{
    mdns_result_t *results = NULL;
    esp_err_t e = mdns_query_ptr("_http", "_tcp", ms, MDNS_MAX, &results);
    if (e != ESP_OK) {
        ESP_LOGD(TAG, "Airzone mDNS query: %s", esp_err_to_name(e));
        return 0;
    }
    int n = 0;
    for (mdns_result_t *r = results; r && n < max; r = r->next) {
        if (!r->hostname || strncasecmp(r->hostname, "AZ", 2) != 0 || strlen(r->hostname) < 8) {
            continue;
        }
        esp_ip4_addr_t ip = {0};
        for (mdns_ip_addr_t *a = r->addr; a && !ip.addr; a = a->next) {
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                ip = a->addr.u_addr.ip4;
            }
        }
        if (!ip.addr && mdns_query_a(r->hostname, 1000, &ip) != ESP_OK) {
            continue;
        }
        snprintf(ips[n], sizeof(ips[n]), IPSTR, IP2STR(&ip));
        bool twice = false;
        for (int i = 0; i < n; i++) {
            twice |= strcmp(ips[i], ips[n]) == 0;
        }
        n += !twice;
    }
    mdns_query_results_free(results);
    return n;
}

// ---- Devices ------------------------------------------------------------------------

// With s_lock held.
static az_dev_t *dev_find(const char *mac)
{
    az_dev_t *d = s_devs;
    while (d && strcmp(d->mac, mac) != 0) {
        d = d->next;
    }
    return d;
}

static void dev_put(az_dev_t *d)
{
    if (!d) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool last = --d->refs == 0;
    if (last) {
        az_dev_t **at = &s_devs;
        while (*at != d) {
            at = &(*at)->next;
        }
        *at = d->next;
    }
    xSemaphoreGive(s_lock);
    if (last) {
        vSemaphoreDelete(d->lock);
        free(d->systems);
        free(d->zones);
        free(d);
    }
}

static az_dev_t *dev_get(const char *mac, const char *ip, uint16_t port)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    az_dev_t *d = dev_find(mac);
    if (!d && (d = calloc(1, sizeof(*d))) != NULL) {
        d->lock = xSemaphoreCreateMutex();
        if (d->lock) {
            snprintf(d->mac, sizeof(d->mac), "%s", mac);
            snprintf(d->link.ip, sizeof(d->link.ip), "%s", ip);
            d->link.port = port;
            d->next = s_devs;
            s_devs = d;
        } else {
            free(d);
            d = NULL;
        }
    }
    if (d) {
        d->refs++;
    }
    xSemaphoreGive(s_lock);
    return d;
}

// Whether the device at the address is this one: a router may have given
// the address to another, and a change would reach somebody else's zone.
// Asked again now and then, after a failure, and once the bridge was off
// the network.
static bool is_checked(const az_dev_t *d, uint32_t within_ms)
{
    return d->checked && d->ups == kb_core_network_ups() && now_ms() - d->checked_ms < within_ms;
}

static esp_err_t check(az_dev_t *d, char *err, size_t len)
{
    az_server_t s;
    d->ups = kb_core_network_ups();
    esp_err_t e = ask_server(&d->link, REQUEST_MS, &s, err, len);
    if (e == ESP_OK && strcmp(s.mac, d->mac) != 0) {
        snprintf(err, len, "Another device has this address now");
        return ESP_ERR_NOT_FOUND;
    }
    if (e == ESP_OK) {
        d->server = s;
        d->checked = true;
        d->checked_ms = now_ms();
    }
    return e;
}

// Look for a device that stopped answering at the other addresses, at most
// every ten minutes. True when it is somewhere else.
static bool relocate(az_dev_t *d)
{
    int64_t now = now_ms();
    if (d->searched_ms && now - d->searched_ms < RELOCATE_EVERY_MS) {
        return false;
    }
    d->searched_ms = now;
    az_ip_t ips[MAX_HOSTS];
    int n = browse(MDNS_MS, ips, MAX_HOSTS);
    for (int i = 0; i < n; i++) {
        if (strcmp(ips[i], d->link.ip) == 0) {
            continue;
        }
        az_link_t l = {.port = d->link.port};
        snprintf(l.ip, sizeof(l.ip), "%.15s", ips[i]);
        az_server_t s;
        char err[KB_ERR_LEN];
        if (ask_server(&l, SEARCH_REQUEST_MS, &s, err, sizeof(err)) == ESP_OK && strcmp(s.mac, d->mac) == 0) {
            ESP_LOGI(TAG, "Airzone %s found at %s (was %s)", d->mac, l.ip, d->link.ip);
            d->link = l;
            d->server = s;
            d->checked = true;
            d->checked_ms = now_ms();
            return true;
        }
    }
    return false;
}

// The systems the device's units are in, bit n for system n.
static uint64_t systems_in_use(const az_dev_t *d)
{
    uint64_t bits = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (const az_unit_t *u = s_units; u; u = u->next) {
        bits |= u->dev == d ? 1ull << u->system : 0;
    }
    xSemaphoreGive(s_lock);
    return bits;
}

static esp_err_t read_zones(az_dev_t *d, az_zone_t **zones, int *n, char *err, size_t len)
{
    az_refusal_t refused = AZ_REFUSED_NOT;
    if (!d->one_by_one) {
        esp_err_t e = ask_zones(&d->link, 0, REQUEST_MS, zones, n, &refused, err, len);
        if (!too_much(e, refused)) {
            return e;
        }
        ESP_LOGI(TAG, "Airzone %s: %s; asking for one system at a time", d->mac, err);
        d->one_by_one = true;
    }
    uint64_t systems = systems_in_use(d);
    esp_err_t e = ESP_OK;
    for (int s = 1; s <= AZ_MAX_ID && e == ESP_OK; s++) {
        if (systems & (1ull << s)) {
            e = ask_zones(&d->link, s, REQUEST_MS, zones, n, &refused, err, len);
            // A system that is gone fails its own units, not the others.
            e = e == ESP_ERR_INVALID_ARG && refused == AZ_REFUSED_ID ? ESP_OK : e;
        }
    }
    return e;
}

// Read the device. With its lock held.
static void refresh(az_dev_t *d)
{
    char err[KB_ERR_LEN] = "";
    az_zone_t *zones = NULL;
    int n = 0;
    int64_t began = now_ms();
    esp_err_t e = is_checked(d, CHECK_MS) ? ESP_OK : check(d, err, sizeof(err));
    if (e == ESP_OK) {
        e = read_zones(d, &zones, &n, err, sizeof(err));
    }
    if (e != ESP_OK) {
        d->fails++;
        d->checked = false;
        if ((e == ESP_ERR_NOT_FOUND || d->fails >= RELOCATE_AFTER_FAILS) && relocate(d)) {
            free(zones);
            zones = NULL;
            n = 0;
            began = now_ms();
            e = read_zones(d, &zones, &n, err, sizeof(err));
        }
    }
    d->seq++;
    d->read_ms = began;
    d->err = e;
    if (e != ESP_OK) {
        free(zones);
        snprintf(d->why, sizeof(d->why), "%s", err);
        return;
    }
    d->fails = 0;
    free(d->zones);
    d->zones = zones;
    d->n_zones = n;
    if (!d->described) {
        // What the systems are, for the units' pages. A device that doesn't
        // say it is asked again after the next start.
        d->described = true;
        ask_systems(&d->link, AZ_ALL_SYSTEMS, REQUEST_MS, &d->systems, &d->n_systems, err, sizeof(err));
    }
}

// Take a device for a reading, once its last change has settled: what is
// read before may be the old state, and would undo the change on the page.
static void take_settled(az_dev_t *d)
{
    xSemaphoreTake(d->lock, portMAX_DELAY);
    int64_t left;
    for (int i = 0; i < 4 && (left = d->settled_ms - now_ms()) > 0; i++) {
        xSemaphoreGive(d->lock);
        vTaskDelay(pdMS_TO_TICKS((uint32_t)left) + 1);
        xSemaphoreTake(d->lock, portMAX_DELAY);
    }
}

// What a person can set, as one number: a zone whose number changed with
// another one's reading is worth a poll at once.
static uint32_t look_of(const az_zone_t *z, const az_zone_t *master)
{
    uint8_t mode = z->mode ? z->mode : master ? master->mode : 0;
    const int parts[] = {z->on, mode, z->speed, z->swing_v, z->swing_h, (int)(z->setpoint * 10), (int)(z->cool * 10),
                         (int)(z->heat * 10)};
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        h = (h ^ (uint32_t)parts[i]) * 16777619u;
    }
    return h;
}

// The main zone's mode is every zone's: after a reading for one unit, the
// others that it shows changed are polled, which costs no request.
static void tell_others(const az_dev_t *d, const az_unit_t *by)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (az_unit_t *u = s_units; u; u = u->next) {
        const az_zone_t *z = u != by && u->dev == d && u->seen ? az_zone_find(d->zones, d->n_zones, u->system, u->zone)
                                                               : NULL;
        if (z && look_of(z, az_zone_master(d->zones, d->n_zones, z)) != u->look) {
            kb_unit_request_poll(u->unit);
        }
    }
    xSemaphoreGive(s_lock);
}

// ---- kb_integration_t -----------------------------------------------------------------

static const char *cfg_str(const cJSON *cfg, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, key));
    return s ? s : "";
}

static int cfg_int(const cJSON *cfg, const char *key, int most, int fallback)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(cfg, key);
    return cJSON_IsNumber(v) && v->valueint > 0 && v->valueint <= most ? v->valueint : fallback;
}

static void mac_text(const char *mac, char out[KB_MAC_LEN])
{
    snprintf(out, KB_MAC_LEN, "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s", mac, mac + 2, mac + 4, mac + 6, mac + 8, mac + 10);
}

static esp_err_t airzone_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    const char *mac = cfg_str(cfg, "mac"), *ip = cfg_str(cfg, "ip");
    int system = cfg_int(cfg, "system", AZ_MAX_ID, 0), zone = cfg_int(cfg, "zone", AZ_MAX_ID, 0);
    if (strlen(mac) != AZ_MAC_LEN - 1 || !ip[0] || !system || !zone) {
        kb_unit_set_error(unit, "No device or zone stored");
        return ESP_ERR_INVALID_ARG;
    }
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        kb_unit_set_unsupported(unit, "needs_full");
        return ESP_ERR_NOT_SUPPORTED;
    }
    az_unit_t *u = calloc(1, sizeof(*u));
    az_dev_t *d = u ? dev_get(mac, ip, (uint16_t)cfg_int(cfg, "port", 65535, AZ_PORT)) : NULL;
    if (!d) {
        free(u);
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    u->cfg = cfg;
    u->dev = d;
    u->system = (uint8_t)system;
    u->zone = (uint8_t)zone;
    char text[KB_MAC_LEN];
    mac_text(mac, text);
    kb_unit_set_info(unit, ip, text, AZ_PROTOCOL, NULL, NULL);
    // Zones of one device share its MAC address: the unit's own id tells
    // them apart in the home apps.
    kb_unit_set_identity(unit, NULL, NULL, kb_unit_local_id(unit));
    xSemaphoreTake(s_lock, portMAX_DELAY);
    u->next = s_units;
    s_units = u;
    xSemaphoreGive(s_lock);
    *drv = u;
    return ESP_OK;
}

static void airzone_close(kb_unit_t *unit, void *drv)
{
    (void)unit;
    az_unit_t *u = drv;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    az_unit_t **at = &s_units;
    while (*at != u) {
        at = &(*at)->next;
    }
    *at = u->next;
    xSemaphoreGive(s_lock);
    dev_put(u->dev);
    free(u);
}

// Once per start: what the device says the unit is. And its address, when
// the device was found at another one.
static void describe(az_unit_t *u)
{
    const az_dev_t *d = u->dev;
    if (strcmp(cfg_str(u->cfg, "ip"), d->link.ip) != 0) {
        cJSON_DeleteItemFromObjectCaseSensitive(u->cfg, "ip");
        cJSON_AddStringToObject(u->cfg, "ip", d->link.ip);
        kb_unit_save_cfg(u->unit);
        kb_unit_set_info(u->unit, d->link.ip, NULL, NULL, NULL, NULL);
    }
    if (!u->described) {
        u->described = true;
        const az_system_t *s = system_of(d->systems, d->n_systems, u->system);
        char model[AZ_MODEL_LEN];
        az_model(&d->server, s, model);
        // Without the systems' answer, a model known from before stays.
        kb_unit_set_info(u->unit, NULL, NULL, NULL, d->server.fw[0] ? d->server.fw : NULL, s ? model : NULL);
    }
}

static void zone_name(const char *mac, bool aidoo, const char *name, int system, int zone, char *out, size_t n)
{
    char end[5];
    for (int i = 0; i < 5; i++) {
        end[i] = (char)toupper((unsigned char)mac[8 + i]);
    }
    if (name[0]) {
        snprintf(out, n, "%s", name);
    } else if (aidoo) {
        snprintf(out, n, "Aidoo Pro %s", end);
    } else {
        snprintf(out, n, "Airzone %s %d-%d", end, system, zone);
    }
}

// Tell the page whose the mode is: the main zone's, or nobody's that is
// known, where a system has several and doesn't say which one counts.
static void set_mode_by(az_unit_t *u, const az_zone_t *z, const az_zone_t *master)
{
    char local[KB_ID_LEN - sizeof(AZ_INTEGRATION_ID)] = "", name[AZ_NAME_LEN] = "";
    if (master && master != z) {
        az_local_id(u->dev->mac, master->system, master->zone, local, sizeof(local));
        zone_name(u->dev->mac, false, master->name, master->system, master->zone, name, sizeof(name));
    }
    kb_unit_set_mode_by(u->unit, local, master == z ? NULL : name);
}

static esp_err_t airzone_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    az_unit_t *u = drv;
    az_dev_t *d = u->dev;
    take_settled(d);
    // A reading made for another zone serves this one too, once: a poll
    // that already had it wants to know what is new. So a device that is
    // off is waited for once per round, not once per zone.
    if (!d->seq || d->seq == u->seen || now_ms() - d->read_ms > FRESH_MS || d->read_ms < d->settled_ms) {
        refresh(d);
        if (d->err == ESP_OK) {
            tell_others(d, u);
        }
    }
    u->seen = d->seq;
    esp_err_t e = d->err;
    const az_zone_t *z = e == ESP_OK ? az_zone_find(d->zones, d->n_zones, u->system, u->zone) : NULL;
    if (z) {
        const az_zone_t *master = az_zone_master(d->zones, d->n_zones, z);
        az_zone_to_kb(z, master, state, caps);
        u->look = look_of(z, master);
        set_mode_by(u, z, master);
        if (strcmp(u->error, z->error) != 0) {
            snprintf(u->error, sizeof(u->error), "%s", z->error);
            ESP_LOGW(TAG, "%s: %s%s", kb_unit_id(unit), z->error[0] ? "the zone reports " : "the zone's error is gone",
                     z->error);
        }
        describe(u);
        kb_unit_set_via_cloud(unit, false);
    } else if (e == ESP_OK) {
        kb_unit_set_error(unit, "The device doesn't list zone %d of system %d", u->zone, u->system);
        e = ESP_ERR_NOT_FOUND;
    } else {
        kb_unit_set_error(unit, "%s", d->why);
    }
    xSemaphoreGive(d->lock);
    return e;
}

// Send what a change takes. With the device's lock held. `not_mine` tells
// that it was refused for its mode, which the main zone sets.
static esp_err_t send_change(az_unit_t *u, const kb_state_t *current, const kb_change_t *change, bool without_mode,
                             bool *not_mine, uint32_t *left_out, char *err, size_t len)
{
    *left_out = 0;
    *not_mine = false;
    az_dev_t *d = u->dev;
    if (!d->seq || d->err != ESP_OK || !is_checked(d, CHECKED_MS)) {
        refresh(d);
    }
    const az_zone_t *z = d->err == ESP_OK ? az_zone_find(d->zones, d->n_zones, u->system, u->zone) : NULL;
    if (!z) {
        snprintf(err, len, "%s", d->err != ESP_OK ? d->why : "The device doesn't list the zone");
        return d->err != ESP_OK ? d->err : ESP_ERR_NOT_FOUND;
    }
    const az_zone_t *master = az_zone_master(d->zones, d->n_zones, z);
    const char *name = master && master->name[0] ? master->name : "the main one";
    cJSON *put[2];
    switch (az_plan(z, master, current, change, without_mode, put, left_out)) {
    case AZ_PLAN_OK:
        break;
    case AZ_PLAN_NOT_MASTER:
        *not_mine = true;
        snprintf(err, len, "Only the main zone (%.20s) changes the mode", name);
        return ESP_ERR_NOT_SUPPORTED;
    case AZ_PLAN_STOPPED:
        *not_mine = true;
        snprintf(err, len, "The system is stopped in its main zone (%.20s)", name);
        return ESP_ERR_NOT_SUPPORTED;
    case AZ_PLAN_NO_MODE:
        snprintf(err, len, "The unit doesn't have this mode");
        return ESP_ERR_NOT_SUPPORTED;
    default:
        snprintf(err, len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = ESP_OK;
    for (int i = 0; i < 2; i++) {
        char *json = put[i] && e == ESP_OK ? cJSON_PrintUnformatted(put[i]) : NULL;
        if (json) {
            cJSON *reply = NULL;
            az_refusal_t refused;
            e = ask(&d->link, "PUT", "hvac", json, REQUEST_MS, &reply, &refused, err, len);
            if (e == ESP_OK && !cJSON_GetObjectItem(reply, "data")) {
                snprintf(err, len, "The device didn't confirm the change");
                e = ESP_ERR_INVALID_RESPONSE;
            }
            if (e == ESP_OK) {
                az_zones_confirm(d->zones, d->n_zones, u->system, u->zone, put[i]);
            }
            cJSON_Delete(reply);
        } else if (put[i] && e == ESP_OK) {
            snprintf(err, len, "Out of memory");
            e = ESP_ERR_NO_MEM;
        }
        cJSON_free(json);
        cJSON_Delete(put[i]);
    }
    d->checked &= e == ESP_OK;
    // Sent, perhaps in part.
    d->settled_ms = now_ms() + SETTLE_MS;
    return e;
}

static esp_err_t airzone_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    az_unit_t *u = drv;
    az_dev_t *d = u->dev;
    char err[KB_ERR_LEN] = "";
    bool not_mine;
    uint32_t left_out;
    kb_change_t c = *change;
    if ((c.mask & KB_CHG_SETPOINT) && !(c.mask & KB_CHG_MODE) && c.setpoint_mode < 0 && u->left_ms &&
        now_ms() - u->left_ms < LEFT_MS) {
        c.setpoint_mode = u->left_mode; // MQTT sends the mode and its target one after the other
    }
    xSemaphoreTake(d->lock, portMAX_DELAY);
    esp_err_t e = send_change(u, current, &c, false, &not_mine, &left_out, err, sizeof(err));
    xSemaphoreGive(d->lock);
    if (not_mine) {
        // A scene that cools every room tells them all at once, in any
        // order: the main zone may be about to get the same mode. If it
        // doesn't, the rest goes out without the mode: in Matter and Home
        // Assistant choosing a mode is the way to turn a room on.
        int64_t refused = now_ms();
        vTaskDelay(pdMS_TO_TICKS(MAIN_ZONE_MS));
        take_settled(d);
        if (d->read_ms < refused) {
            refresh(d);
        }
        e = send_change(u, current, &c, true, &not_mine, &left_out, err, sizeof(err));
        xSemaphoreGive(d->lock);
    }
    if (e != ESP_OK) {
        kb_unit_set_error(unit, "%s", err);
        return e;
    }
    // A target kept for another mode isn't the present one either.
    const bool later = (left_out & KB_CHG_MODE) || c.setpoint_mode != change->setpoint_mode;
    kb_unit_left_out(unit, left_out | (later ? KB_CHG_SETPOINT : 0));
    if (left_out) {
        if (left_out & KB_CHG_MODE) {
            u->left_ms = now_ms();
            u->left_mode = (int8_t)c.mode;
        }
        ESP_LOGI(TAG, "%s: not sent:%s%s", kb_unit_id(unit),
                 left_out & KB_CHG_MODE ? " the mode (the main zone sets it)" : "",
                 left_out & KB_CHG_SETPOINT ? " the target (another mode's)" : "");
    }
    return e;
}

static bool airzone_runs_reduced(const cJSON *cfg)
{
    (void)cfg;
    return false;
}

// ---- Discovery ------------------------------------------------------------------------

// One row: a zone, or with `z` NULL a system that has none.
static void report(const az_link_t *l, const az_server_t *s, const az_system_t *sys, const az_zone_t *z, int system,
                   kb_found_cb found, void *ctx)
{
    kb_candidate_t *c = calloc(1, sizeof(*c));
    if (!c) {
        return;
    }
    char local[KB_ID_LEN - sizeof(AZ_INTEGRATION_ID)];
    az_local_id(s->mac, system, z ? z->zone : 0, local, sizeof(local));
    snprintf(c->id, sizeof(c->id), AZ_INTEGRATION_ID ":%s", local);
    zone_name(s->mac, s->aidoo, z ? z->name : "", system, z ? z->zone : 0, c->name, sizeof(c->name));
    snprintf(c->protocol, sizeof(c->protocol), AZ_PROTOCOL);
    snprintf(c->ip, sizeof(c->ip), "%s", l->ip);
    mac_text(s->mac, c->mac);
    az_model(s, sys, c->model);
    snprintf(c->firmware, sizeof(c->firmware), "%s", s->fw);
    const int tech = sys ? sys->tech : AZ_TECH_UNKNOWN;
    const bool recovery = tech == AZ_TECH_RECOVERY || (z && z->recovery);
    c->kind = recovery ? KB_KIND_VENTILATOR : KB_KIND_CLIMATE;
    c->status = KB_CAND_READY;
    if (!z || recovery || z->water || tech == AZ_TECH_WATER || tech == AZ_TECH_HOT_WATER) {
        c->kind = recovery ? KB_KIND_VENTILATOR : KB_KIND_UNKNOWN;
        c->status = KB_CAND_UNSUPPORTED;
        snprintf(c->reason, sizeof(c->reason), "unsupported_type");
    } else if (kb_core_edition() == KB_EDITION_REDUCED) {
        c->status = KB_CAND_UNSUPPORTED;
        snprintf(c->reason, sizeof(c->reason), "needs_full");
    }
    c->cfg = cJSON_CreateObject();
    if (c->cfg && cJSON_AddStringToObject(c->cfg, "ip", l->ip) && cJSON_AddNumberToObject(c->cfg, "port", l->port) &&
        cJSON_AddStringToObject(c->cfg, "mac", s->mac) && cJSON_AddNumberToObject(c->cfg, "system", system) &&
        cJSON_AddNumberToObject(c->cfg, "zone", z ? z->zone : 0)) {
        found(c, ctx);
    } else {
        cJSON_Delete(c->cfg);
    }
    free(c);
}

static uint32_t left_ms(int64_t deadline)
{
    int64_t l = deadline - now_ms();
    return l < 0 ? 0 : l < SEARCH_REQUEST_MS ? (uint32_t)l : SEARCH_REQUEST_MS;
}

// Every zone of the device at an address. ESP_ERR_NOT_FOUND when none
// answers there.
static esp_err_t look_at(az_link_t *l, int64_t deadline, kb_found_cb found, void *ctx)
{
    char err[KB_ERR_LEN] = "";
    az_server_t server;
    esp_err_t e = ask_server(l, left_ms(deadline), &server, err, sizeof(err));
    if (e != ESP_OK) {
        // An answer that is an error comes from the right kind of device.
        if (e == ESP_ERR_INVALID_ARG || e == ESP_ERR_NOT_SUPPORTED) {
            ESP_LOGW(TAG, "Airzone at %s: %s; its firmware may be too old", l->ip, err);
        } else {
            ESP_LOGD(TAG, "Airzone at %s: %s", l->ip, err);
        }
        return e == ESP_ERR_NO_MEM ? e : ESP_ERR_NOT_FOUND;
    }
    az_system_t *systems = NULL;
    az_zone_t *zones = NULL;
    int n_systems = 0, n = 0;
    ask_systems(l, AZ_ALL_SYSTEMS, left_ms(deadline), &systems, &n_systems, err, sizeof(err));
    az_refusal_t refused;
    e = ask_zones(l, 0, left_ms(deadline), &zones, &n, &refused, err, sizeof(err));
    if (too_much(e, refused)) {
        e = ESP_OK;
        int count = n_systems ? n_systems : MAX_TRIED_SYSTEMS;
        for (int i = 0; i < count && left_ms(deadline); i++) {
            ask_zones(l, n_systems ? systems[i].system : i + 1, left_ms(deadline), &zones, &n, &refused, err,
                      sizeof(err));
        }
    }
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "Airzone at %s: %s", l->ip, err);
    }
    for (int i = 0; i < n; i++) {
        report(l, &server, system_of(systems, n_systems, zones[i].system), &zones[i], zones[i].system, found, ctx);
    }
    for (int i = 0; i < n_systems; i++) {
        bool other = systems[i].tech > AZ_TECH_AIR;
        for (int k = 0; k < n && other; k++) {
            other = zones[k].system != systems[i].system;
        }
        if (other) {
            report(l, &server, &systems[i], NULL, systems[i].system, found, ctx);
        }
    }
    free(systems);
    free(zones);
    return n || e == ESP_OK ? ESP_OK : e == ESP_ERR_NO_MEM ? e : ESP_ERR_NOT_FOUND;
}

// The same, taking turns with the units of a device that is already added.
static esp_err_t look(const char *ip, uint16_t port, int64_t deadline, kb_found_cb found, void *ctx)
{
    az_link_t l = {.port = port};
    snprintf(l.ip, sizeof(l.ip), "%s", ip);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    az_dev_t *d = s_devs;
    // An address that changes meanwhile costs a device two requests at
    // once, which it says and is asked again for.
    while (d && strcmp(d->link.ip, ip) != 0) {
        d = d->next;
    }
    if (d) {
        d->refs++;
    }
    xSemaphoreGive(s_lock);
    esp_err_t e = ESP_ERR_NOT_FOUND;
    if (!d) {
        e = look_at(&l, deadline, found, ctx);
    } else if (xSemaphoreTake(d->lock, pdMS_TO_TICKS(left_ms(deadline))) == pdTRUE) {
        l.last_ms = d->link.last_ms;
        e = look_at(&l, deadline, found, ctx);
        d->link.last_ms = l.last_ms;
        xSemaphoreGive(d->lock);
    }
    dev_put(d);
    return e;
}

static esp_err_t airzone_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    int64_t deadline = now_ms() + timeout_ms - 300;
    az_ip_t ips[MAX_HOSTS];
    int n = browse(timeout_ms / 3 < MDNS_MS ? timeout_ms / 3 : MDNS_MS, ips, MAX_HOSTS), answered = 0;
    for (int i = 0; i < n && left_ms(deadline); i++) {
        answered += look(ips[i], AZ_PORT, deadline, found, ctx) == ESP_OK;
    }
    if (n) {
        ESP_LOGI(TAG, "Airzone: %d device(s) found by mDNS, %d answered", n, answered);
    }
    return ESP_OK;
}

static esp_err_t airzone_probe(const char *address, uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    char host[64], ip[KB_IP_LEN];
    const char *colon = strchr(address, ':');
    size_t n = colon ? (size_t)(colon - address) : strlen(address);
    int port = AZ_PORT;
    if (colon) {
        char *end;
        long p = strtol(colon + 1, &end, 10);
        if (*end || end == colon + 1 || p <= 0 || p > 65535) {
            return ESP_ERR_INVALID_ARG;
        }
        port = (int)p;
    }
    if (!n || n >= sizeof(host)) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(host, address, n);
    host[n] = '\0';
    int64_t deadline = now_ms() + timeout_ms - 300;
    if (az_resolve(host, ip, sizeof(ip)) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    return look(ip, (uint16_t)port, deadline, found, ctx);
}

static const kb_integration_t s_airzone = {
    .id = AZ_INTEGRATION_ID,
    .brand = AZ_BRAND,
    .unit_stack = UNIT_STACK,
    .runs_reduced = airzone_runs_reduced,
    .min_gap_ms = GAP_MS,
    .poll_ms = POLL_MS,
    .discover = airzone_discover,
    .probe = airzone_probe,
    .open = airzone_open,
    .poll = airzone_poll,
    .apply = airzone_apply,
    .close = airzone_close,
};

const kb_integration_t *kb_int_airzone(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    return s_lock ? &s_airzone : NULL;
}
