// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Daikin integration: discovery, adding by address, credentials and
// the per-unit callbacks, which hand over to the protocol files.

#include "kb_int_daikin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "daikin_disc.h"
#include "daikin_kv.h"
#include "daikin_priv.h"
#include "daikin_udp.h"
#include "kb_core.h"
#include "kb_crypto.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#define DISC_MAX 16
#define PROBE_REQUEST_MS 2000      // longest wait for one discovery request
#define DETECT_REQUEST_MS 5000     // the same when a unit's protocol is detected on poll
#define DETECT_TOTAL_MS 15000
// Some of these adapters take over 10 s to answer their first request.
#define VERIFY_TIMEOUT_MS 20000
#define REDISCOVER_AFTER_FAILS 3
#define REDISCOVER_EVERY_US (10LL * 60 * 1000000)
#define REDISCOVER_SCAN_MS 3000
#define UNIT_STACK 5120
#define UNIT_STACK_TLS 8192

// ---- Shared helpers --------------------------------------------------------------

uint32_t dk_timeout_ms(void)
{
    return CONFIG_KB_INT_DAIKIN_TIMEOUT_MS;
}

size_t dk_max_reply(void)
{
    return CONFIG_KB_INT_DAIKIN_MAX_REPLY;
}

uint32_t dk_gap_ms(dk_proto_t p)
{
    switch (p) {
    case DK_PROTO_DSIOT:
    case DK_PROTO_NONE:
        return DK_GAP_DSIOT_MS;
    case DK_PROTO_SKYFI:
        return DK_GAP_SKYFI_MS;
    default:
        return DK_GAP_BRP_MS;
    }
}

void dk_uuid(char out[33])
{
    // An RFC 4122 version 3 UUID in the OID namespace, as 32 hex digits:
    // one per bridge and the same on every start, so the adapter's few
    // terminal slots are not used up.
    static const uint8_t NAMESPACE_OID[16] = {0x6b, 0xa7, 0xb8, 0x12, 0x9d, 0xad, 0x11, 0xd1,
                                              0x80, 0xb4, 0x00, 0xc0, 0x4f, 0xd4, 0x30, 0xc8};
    uint8_t input[16 + 48];
    memcpy(input, NAMESPACE_OID, sizeof(NAMESPACE_OID));
    int n = snprintf((char *)input + 16, 48, "kazebridge32-%s", kb_core_bridge_mac_hex());
    if (n < 0 || n >= 48) {
        n = 47;
    }
    uint8_t hash[16];
    kb_md5(input, 16 + (size_t)n, hash);
    hash[6] = (uint8_t)((hash[6] & 0x0f) | 0x30);
    hash[8] = (uint8_t)((hash[8] & 0x3f) | 0x80);
    for (int i = 0; i < 16; i++) {
        snprintf(out + i * 2, 3, "%02x", hash[i]);
    }
}

char *dk_strdup_n(const char *s, size_t n)
{
    char *d = malloc(n + 1);
    if (d) {
        memcpy(d, s, n);
        d[n] = '\0';
    }
    return d;
}

bool dk_check_mac(dk_unit_t *u, const char *reported)
{
    char m[13];
    if (!u->mac[0] || !dk_mac_norm(reported, m)) {
        return true;
    }
    if (strcmp(m, u->mac) == 0) {
        u->mismatch = false;
        return true;
    }
    u->mismatch = true;
    kb_unit_set_error(u->unit, "Another adapter answers at %s", u->c.ip);
    return false;
}

static dk_http_t *session_to(const char *host, uint16_t port, bool tls, bool with_uuid, uint32_t timeout_ms,
                             uint32_t gap_ms, bool quiet)
{
    char uuid[33];
    if (with_uuid) {
        dk_uuid(uuid);
    }
    dk_http_opts_t o = {
        .host = host,
        .port = port,
        .tls = tls,
        .uuid = with_uuid ? uuid : NULL,
        .timeout_ms = timeout_ms,
        .gap_ms = gap_ms,
        .max_reply = dk_max_reply(),
        .quiet = quiet,
    };
    return dk_http_new(&o);
}

dk_http_t *dk_session(dk_unit_t *u, bool tls, bool with_uuid)
{
    uint16_t port = u->c.port ? u->c.port : dk_proto_default_port(u->proto);
    dk_http_t *h = session_to(u->c.ip, port, tls, with_uuid, dk_timeout_ms(), dk_gap_ms(u->proto), false);
    if (!h) {
        kb_unit_set_error(u->unit, "Out of memory");
    }
    return h;
}

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static uint32_t left_ms(int64_t deadline_us, uint32_t cap_ms)
{
    int64_t left = (deadline_us - now_us()) / 1000;
    if (left <= 0) {
        return 0;
    }
    return left < (int64_t)cap_ms ? (uint32_t)left : cap_ms;
}

// ---- Protocol detection -----------------------------------------------------------

typedef struct {
    dk_ident_t id;
    bool secure;              // a BRP072C: needs its key
    bool cloud_only;          // it says so, or answers and has none of the three
} detect_t;

// Which protocol answers at host:port: dsiot, then BRP069, then AirBase,
// each request bounded by the deadline. DK_PROTO_NONE when none did (or
// the time ran out); `out` then may still say secure or cloud-only.
static dk_proto_t detect(const char *host, uint16_t port, int64_t deadline_us, uint32_t request_ms, detect_t *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t t = left_ms(deadline_us, request_ms);
    if (t < 300) {
        return DK_PROTO_NONE;
    }
    dk_http_t *h = session_to(host, port, false, false, t, DK_GAP_DSIOT_MS, true);
    if (!h) {
        return DK_PROTO_NONE;
    }
    bool rate_limited = false;
    dk_seen_t seen = {0};
    dk_ident_t named = {0};   // what the BRP069 pass read; the AirBase pass starts empty
    esp_err_t e = dk_dsiot_ident(h, &out->id, &rate_limited, &seen.dsiot);
    dk_http_free(h);
    if (e == ESP_OK) {
        // Only dsiot controllers answer with HTTP 429.
        return DK_PROTO_DSIOT;
    }
    if (e == ESP_FAIL || e == ESP_ERR_NO_MEM) {
        // Nothing takes HTTP connections there.
        return DK_PROTO_NONE;
    }
    for (int airbase = 0; airbase < 2; airbase++) {
        t = left_ms(deadline_us, request_ms);
        if (t < 300) {
            return DK_PROTO_NONE;
        }
        h = session_to(host, port, false, false, t, DK_GAP_BRP_MS, true);
        if (!h) {
            return DK_PROTO_NONE;
        }
        e = dk_brp_ident(h, airbase, deadline_us, &out->id, &out->secure, &out->cloud_only,
                         airbase ? &seen.airbase : &seen.brp);
        dk_http_free(h);
        if (e == ESP_OK) {
            if (out->secure || out->cloud_only) {
                return DK_PROTO_NONE;
            }
            return airbase ? DK_PROTO_AIRBASE : DK_PROTO_BRP069;
        }
        if (e == ESP_FAIL || e == ESP_ERR_NO_MEM) {
            return DK_PROTO_NONE;
        }
        if (!airbase) {
            named = out->id;
        }
    }
    if (dk_no_local_api(&seen)) {
        out->cloud_only = true;
        out->id = named;
        ESP_LOGI(DK_TAG, "%s answers, but has no local interface (HTTP 404)", host);
    }
    return DK_PROTO_NONE;
}

// ---- Reporting candidates ---------------------------------------------------------

static void report(kb_found_cb found, void *ctx, const char *host, uint16_t port, const char *mac12, const char *name,
                   const char *firmware, dk_proto_t proto, kb_cand_status_t status, const char *reason)
{
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    if (proto == DK_PROTO_SKYFI) {
        dk_unit_id_skyfi(host, port, c.id, sizeof(c.id));
    } else {
        dk_unit_id_mac(mac12, c.id, sizeof(c.id));
    }
    if (name && name[0]) {
        dk_utf8_copy(c.name, sizeof(c.name), name);
    } else if (mac12 && mac12[0]) {
        dk_default_name(mac12, c.name, sizeof(c.name));
    } else {
        snprintf(c.name, sizeof(c.name), "Daikin SkyFi");
    }
    if (proto != DK_PROTO_NONE) {
        snprintf(c.protocol, sizeof(c.protocol), "%s", dk_proto_label(proto));
    }
    snprintf(c.ip, sizeof(c.ip), "%s", host);
    if (mac12 && mac12[0]) {
        dk_mac_colons(mac12, c.mac);
    }
    if (firmware) {
        snprintf(c.firmware, sizeof(c.firmware), "%s", firmware);
    }
    c.kind = KB_KIND_CLIMATE;
    if (kb_core_edition() == KB_EDITION_REDUCED && proto != DK_PROTO_NONE && proto != DK_PROTO_DSIOT &&
        status != KB_CAND_UNSUPPORTED) {
        // Listed, so people learn why it can't be added here.
        status = KB_CAND_UNSUPPORTED;
        reason = "needs_full";
    }
    c.status = status;
    if (status == KB_CAND_NEEDS_CREDENTIAL) {
        if (proto == DK_PROTO_SKYFI) {
            c.credential.type = KB_CRED_PASSWORD;
            c.credential.length = DK_PASS_MAX;
        } else {
            c.credential.type = KB_CRED_DIGITS;
            c.credential.length = DK_KEY_DIGITS;
        }
    }
    if (reason) {
        snprintf(c.reason, sizeof(c.reason), "%s", reason);
    }
    c.cfg = dk_cfg_new(host, port, proto);
    if (!c.cfg) {
        return;
    }
    found(&c, ctx);
}

// A unit that answered the UDP probe: report it, after finding its HTTP
// protocol if time allows.
static void report_basic(kb_found_cb found, void *ctx, const char *ip, const dk_basic_t *b, int64_t deadline_us)
{
    if (b->secure) {
        report(found, ctx, ip, 0, b->mac, b->name, b->firmware, DK_PROTO_BRP072C, KB_CAND_NEEDS_CREDENTIAL, NULL);
        return;
    }
    if (b->cloud_only) {
        report(found, ctx, ip, 0, b->mac, b->name, b->firmware, DK_PROTO_NONE, KB_CAND_UNSUPPORTED, "cloud_only");
        return;
    }
    detect_t d;
    // Left empty when time runs out: the first poll finds it.
    dk_proto_t p = detect(ip, 0, deadline_us, PROBE_REQUEST_MS, &d);
    if (d.secure) {
        report(found, ctx, ip, 0, b->mac, b->name, b->firmware, DK_PROTO_BRP072C, KB_CAND_NEEDS_CREDENTIAL, NULL);
    } else if (d.cloud_only) {
        report(found, ctx, ip, 0, b->mac, b->name, b->firmware, DK_PROTO_NONE, KB_CAND_UNSUPPORTED, "cloud_only");
    } else {
        report(found, ctx, ip, 0, b->mac, b->name, b->firmware, p, KB_CAND_READY, NULL);
    }
}

// ---- Discovery --------------------------------------------------------------------

typedef struct {
    char ip[16];
    dk_basic_t b;
} disc_entry_t;

typedef struct {
    disc_entry_t e[DISC_MAX];
    int n;
    const char *want_mac;     // rediscovery: only this adapter
    char found_ip[16];
} disc_t;

static bool on_reply(const char *ip, const char *text, size_t len, void *ctx)
{
    disc_t *d = ctx;
    dk_basic_t b;
    if (!dk_basic_parse(text, len, &b) || !b.mac[0]) {
        return false;
    }
    if (d->want_mac) {
        if (strcmp(b.mac, d->want_mac) == 0) {
            snprintf(d->found_ip, sizeof(d->found_ip), "%s", ip);
            return true;
        }
        return false;
    }
    for (int i = 0; i < d->n; i++) {
        if (strcmp(d->e[i].ip, ip) == 0 || strcmp(d->e[i].b.mac, b.mac) == 0) {
            return false;
        }
    }
    if (d->n < DISC_MAX) {
        snprintf(d->e[d->n].ip, sizeof(d->e[d->n].ip), "%s", ip);
        d->e[d->n].b = b;
        d->n++;
    }
    return false;
}

static esp_err_t dk_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    int64_t deadline = now_us() + ((int64_t)timeout_ms - 300) * 1000;
    uint32_t udp_ms = timeout_ms * 45 / 100;
    udp_ms = udp_ms < 1500 ? 1500 : udp_ms > 4000 ? 4000 : udp_ms;
    disc_t *d = calloc(1, sizeof(*d));
    if (!d) {
        return ESP_ERR_NO_MEM;
    }
    // A rediscovery of one unit may hold the socket for a few seconds.
    esp_err_t e = dk_udp_scan(NULL, udp_ms, 3000, on_reply, d);
    if (e != ESP_OK) {
        free(d);
        return e;
    }
    ESP_LOGI(DK_TAG, "Daikin discovery: %d adapter%s answered", d->n, d->n == 1 ? "" : "s");
    // Those that need no HTTP first, so they are never cut off.
    for (int i = 0; i < d->n; i++) {
        const dk_basic_t *b = &d->e[i].b;
        if (b->secure || b->cloud_only) {
            report_basic(found, ctx, d->e[i].ip, b, deadline);
        }
    }
    for (int i = 0; i < d->n; i++) {
        const dk_basic_t *b = &d->e[i].b;
        if (!b->secure && !b->cloud_only) {
            report_basic(found, ctx, d->e[i].ip, b, deadline);
        }
    }
    free(d);
    return ESP_OK;
}

static bool is_ipv4(const char *s)
{
    int dots = 0;
    for (const char *p = s; *p; p++) {
        if (*p == '.') {
            dots++;
        } else if (*p < '0' || *p > '9') {
            return false;
        }
    }
    return dots == 3;
}

// A SkyFi adapter on `port`: anything answering HTTP there is taken for
// one, which then needs its password (unless it answers without).
static bool probe_skyfi(const char *host, uint16_t port, int64_t deadline_us, kb_found_cb found, void *ctx)
{
    uint32_t t = left_ms(deadline_us, PROBE_REQUEST_MS * 2);
    if (t < 300) {
        return false;
    }
    dk_http_t *h = session_to(host, port, false, false, t, DK_GAP_SKYFI_MS, true);
    if (!h) {
        return false;
    }
    char err[KB_ERR_LEN];
    esp_err_t e = dk_skyfi_check(h, "", err, sizeof(err));
    dk_http_free(h);
    if (e == ESP_OK) {
        report(found, ctx, host, port, NULL, NULL, NULL, DK_PROTO_SKYFI, KB_CAND_READY, NULL);
        return true;
    }
    if (e == ESP_ERR_INVALID_ARG) {
        report(found, ctx, host, port, NULL, NULL, NULL, DK_PROTO_SKYFI, KB_CAND_NEEDS_CREDENTIAL, NULL);
        return true;
    }
    return false;
}

static esp_err_t dk_probe(const char *address, uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    char host[KB_IP_LEN];
    uint16_t port = 0;
    if (!dk_split_address(address, host, sizeof(host), &port)) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t deadline = now_us() + ((int64_t)timeout_ms - 300) * 1000;
    bool http_port = port == 0 || port == 80;
    if (!http_port && port != 443) {
        return probe_skyfi(host, port, deadline, found, ctx) ? ESP_OK : ESP_ERR_NOT_FOUND;
    }
    // The UDP probe works unicast too, and tells the secure adapters apart.
    if (is_ipv4(host)) {
        disc_t *d = calloc(1, sizeof(*d));
        if (!d) {
            return ESP_ERR_NO_MEM;
        }
        if (dk_udp_scan(host, 1500, 3000, on_reply, d) == ESP_OK && d->n > 0) {
            report_basic(found, ctx, host, &d->e[0].b, deadline);
            free(d);
            return ESP_OK;
        }
        free(d);
    }
    if (http_port) {
        detect_t det;
        dk_proto_t p = detect(host, port, deadline, PROBE_REQUEST_MS, &det);
        if (det.id.mac[0]) {
            if (det.secure) {
                report(found, ctx, host, port, det.id.mac, det.id.name, det.id.firmware, DK_PROTO_BRP072C,
                       KB_CAND_NEEDS_CREDENTIAL, NULL);
                return ESP_OK;
            }
            if (det.cloud_only) {
                report(found, ctx, host, port, det.id.mac, det.id.name, det.id.firmware, DK_PROTO_NONE,
                       KB_CAND_UNSUPPORTED, "cloud_only");
                return ESP_OK;
            }
            if (p != DK_PROTO_NONE) {
                report(found, ctx, host, port, det.id.mac, det.id.name, det.id.firmware, p, KB_CAND_READY, NULL);
                return ESP_OK;
            }
        }
        if (port == 0 && probe_skyfi(host, dk_proto_default_port(DK_PROTO_SKYFI), deadline, found, ctx)) {
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

// ---- Credentials --------------------------------------------------------------------

static esp_err_t dk_verify(kb_candidate_t *cand, const char *secret, char *err, size_t err_len)
{
    dk_cfg_t c;
    if (!cand->cfg || !dk_cfg_read(cand->cfg, &c)) {
        snprintf(err, err_len, "No address");
        return ESP_ERR_INVALID_STATE;
    }
    if (!secret) {
        secret = "";
    }
    uint16_t port = c.port ? c.port : dk_proto_default_port(c.proto);
    esp_err_t e;
    if (c.proto == DK_PROTO_BRP072C) {
        if (!dk_key_valid(secret)) {
            snprintf(err, err_len, "The key is 13 digits");
            return ESP_ERR_INVALID_ARG;
        }
        dk_http_t *h = session_to(c.ip, port, true, true, VERIFY_TIMEOUT_MS, DK_GAP_BRP_MS, false);
        if (!h) {
            snprintf(err, err_len, "Out of memory");
            return ESP_ERR_NO_MEM;
        }
        e = dk_brp_register(h, secret, err, err_len);
        dk_http_free(h);
        if (e == ESP_OK) {
            dk_cfg_set_str(cand->cfg, "key", secret);
        }
    } else if (c.proto == DK_PROTO_SKYFI) {
        if (strlen(secret) > DK_PASS_MAX) {
            snprintf(err, err_len, "Password too long");
            return ESP_ERR_INVALID_ARG;
        }
        dk_http_t *h = session_to(c.ip, port, false, false, VERIFY_TIMEOUT_MS, DK_GAP_SKYFI_MS, false);
        if (!h) {
            snprintf(err, err_len, "Out of memory");
            return ESP_ERR_NO_MEM;
        }
        e = dk_skyfi_check(h, secret, err, err_len);
        dk_http_free(h);
        if (e == ESP_OK) {
            dk_cfg_set_str(cand->cfg, "pass", secret);
        }
    } else {
        snprintf(err, err_len, "No credential needed");
        return ESP_ERR_NOT_SUPPORTED;
    }
    ESP_LOGI(DK_TAG, "%s: %s %s%s%s", cand->id, c.proto == DK_PROTO_SKYFI ? "password" : "key",
             e == ESP_OK ? "accepted" : e == ESP_ERR_INVALID_ARG ? "rejected" : "not checked", e == ESP_OK ? "" : ": ",
             e == ESP_OK ? "" : err);
    return e;
}

// ---- Units ------------------------------------------------------------------------

static bool dk_runs_reduced(const cJSON *cfg)
{
    dk_cfg_t c;
    return dk_cfg_read(cfg, &c) && dk_cfg_runs_reduced(&c);
}

static uint32_t dk_stack_for(const cJSON *cfg)
{
    dk_cfg_t c;
    if (!dk_cfg_read(cfg, &c)) {
        return 0;
    }
    // TLS needs the room.
    if (c.proto == DK_PROTO_BRP072C || (!c.proto_stored && c.key[0])) {
        return UNIT_STACK_TLS;
    }
    return 0;
}

static esp_err_t dk_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    dk_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    u->cfg = cfg;
    if (!dk_cfg_read(cfg, &u->c)) {
        kb_unit_set_error(unit, "No adapter address stored");
        free(u);
        return ESP_ERR_INVALID_ARG;
    }
    if (kb_core_edition() == KB_EDITION_REDUCED && !dk_cfg_runs_reduced(&u->c)) {
        kb_unit_set_unsupported(unit, "needs_full");
        free(u);
        return ESP_ERR_NOT_SUPPORTED;
    }
    dk_mac_norm(kb_unit_local_id(unit), u->mac);
    u->proto = u->c.proto;
    if (u->proto == DK_PROTO_NONE && !u->c.proto_stored) {
        if (dk_key_valid(u->c.key)) {
            u->proto = DK_PROTO_BRP072C;
        } else if (u->c.pass[0]) {
            u->proto = DK_PROTO_SKYFI;
        }
    }
    kb_unit_set_gap(unit, dk_gap_ms(u->proto));
    char mac[KB_MAC_LEN] = "";
    if (u->mac[0]) {
        dk_mac_colons(u->mac, mac);
    }
    kb_unit_set_info(unit, u->c.ip, u->mac[0] ? mac : NULL,
                     u->proto != DK_PROTO_NONE ? dk_proto_label(u->proto) : NULL, NULL, NULL);
    *drv = u;
    return ESP_OK;
}

static void free_proto(dk_unit_t *u)
{
    switch (u->proto) {
    case DK_PROTO_DSIOT:
        dk_dsiot_free(u);
        break;
    case DK_PROTO_SKYFI:
        dk_skyfi_free(u);
        break;
    default:
        dk_brp_free(u);
        break;
    }
}

static void dk_close(kb_unit_t *unit, void *drv)
{
    (void)unit;
    dk_unit_t *u = drv;
    if (u) {
        free_proto(u);
        free(u);
    }
}

// A unit stored before its protocol was known: find it now.
static esp_err_t ensure_proto(dk_unit_t *u)
{
    if (u->proto != DK_PROTO_NONE) {
        return ESP_OK;
    }
    detect_t d;
    dk_proto_t p = detect(u->c.ip, u->c.port, now_us() + (int64_t)DETECT_TOTAL_MS * 1000, DETECT_REQUEST_MS, &d);
    if (p == DK_PROTO_NONE) {
        if (d.secure) {
            kb_unit_set_error(u->unit, "Adapter key needed");
            return ESP_ERR_INVALID_STATE;
        }
        if (d.cloud_only) {
            kb_unit_set_error(u->unit, "The adapter is reachable through the cloud only");
            return ESP_ERR_NOT_SUPPORTED;
        }
        kb_unit_set_error(u->unit, "No Daikin protocol answers at %s", u->c.ip);
        return ESP_ERR_NOT_FOUND;
    }
    if (!dk_check_mac(u, d.id.mac)) {
        return ESP_ERR_INVALID_STATE;
    }
    u->proto = p;
    ESP_LOGI(DK_TAG, "%s: speaks %s", kb_unit_id(u->unit), dk_proto_label(p));
    // A protocol stored by a newer firmware stays as it is.
    if (!u->c.proto_stored) {
        dk_cfg_set_str(u->cfg, "proto", dk_proto_key(p));
        u->c.proto = p;
        u->c.proto_stored = true;
        kb_unit_save_cfg(u->unit);
    }
    if (kb_core_edition() == KB_EDITION_REDUCED && p != DK_PROTO_DSIOT) {
        kb_unit_set_unsupported(u->unit, "needs_full");
        return ESP_ERR_NOT_SUPPORTED;
    }
    kb_unit_set_gap(u->unit, dk_gap_ms(p));
    kb_unit_set_info(u->unit, NULL, NULL, dk_proto_label(p), d.id.firmware[0] ? d.id.firmware : NULL, NULL);
    return ESP_OK;
}

static esp_err_t poll_proto(dk_unit_t *u, kb_state_t *st, kb_caps_t *caps)
{
    esp_err_t e = ensure_proto(u);
    if (e != ESP_OK) {
        return e;
    }
    switch (u->proto) {
    case DK_PROTO_DSIOT:
        return dk_dsiot_poll(u, st, caps);
    case DK_PROTO_SKYFI:
        return dk_skyfi_poll(u, st, caps);
    default:
        return dk_brp_poll(u, st, caps);
    }
}

// An adapter that stopped answering, or another one at its address: look
// for its MAC on the network, at most every 10 minutes. True when it was
// found at a new address.
static bool relocate(dk_unit_t *u, esp_err_t e)
{
#if CONFIG_KB_INT_DAIKIN_REDISCOVER
    if (!u->mac[0] || !(u->mismatch || (u->fails >= REDISCOVER_AFTER_FAILS && (e == ESP_ERR_TIMEOUT || e == ESP_FAIL || e == KB_ERR_TLS)))) {
        return false;
    }
    int64_t now = now_us();
    if (u->rediscovered_us && now - u->rediscovered_us < REDISCOVER_EVERY_US) {
        return false;
    }
    u->rediscovered_us = now;
    disc_t *d = calloc(1, sizeof(*d));
    if (!d) {
        return false;
    }
    d->want_mac = u->mac;
    // Skipped when a discovery holds the socket.
    bool moved = dk_udp_scan(NULL, REDISCOVER_SCAN_MS, 0, on_reply, d) == ESP_OK && d->found_ip[0] &&
                 strcmp(d->found_ip, u->c.ip) != 0;
    if (moved) {
        ESP_LOGI(DK_TAG, "%s: adapter found at %s (was %s)", kb_unit_id(u->unit), d->found_ip, u->c.ip);
        snprintf(u->c.ip, sizeof(u->c.ip), "%s", d->found_ip);
        dk_cfg_set_str(u->cfg, "ip", u->c.ip);
        kb_unit_save_cfg(u->unit);
        kb_unit_set_info(u->unit, u->c.ip, NULL, NULL, NULL, NULL);
        u->mismatch = false;
    }
    free(d);
    return moved;
#else
    (void)u;
    (void)e;
    return false;
#endif
}

static esp_err_t dk_poll(kb_unit_t *unit, void *drv, kb_state_t *st, kb_caps_t *caps)
{
    dk_unit_t *u = drv;
    esp_err_t e = poll_proto(u, st, caps);
    if (e != ESP_OK) {
        u->fails++;
        if (relocate(u, e)) {
            e = poll_proto(u, st, caps);
        }
    }
    if (e == ESP_OK) {
        u->fails = 0;
        kb_unit_set_via_cloud(unit, false);
    }
    return e;
}

static esp_err_t dk_apply(kb_unit_t *unit, void *drv, const kb_state_t *cur, const kb_change_t *chg)
{
    (void)unit;
    dk_unit_t *u = drv;
    esp_err_t e = ensure_proto(u);
    if (e != ESP_OK) {
        return e;
    }
    switch (u->proto) {
    case DK_PROTO_DSIOT:
        return dk_dsiot_apply(u, cur, chg);
    case DK_PROTO_SKYFI:
        return dk_skyfi_apply(u, cur, chg);
    default:
        return dk_brp_apply(u, cur, chg);
    }
}

static const kb_integration_t DAIKIN = {
    .id = "daikin",
    .brand = "Daikin",
    .unit_stack = UNIT_STACK,
    .unit_stack_for = dk_stack_for,
    .runs_reduced = dk_runs_reduced,
    // Some adapters report heating on units that only cool (the reference
    // plugin's climateCoolingOnly).
    .offers_cool_only = true,
    .min_gap_ms = DK_GAP_DSIOT_MS,
    .poll_ms = 30000,
    .account = NULL,
    .discover = dk_discover,
    .probe = dk_probe,
    .verify_credential = dk_verify,
    .open = dk_open,
    .poll = dk_poll,
    .apply = dk_apply,
    .close = dk_close,
};

const kb_integration_t *kb_int_daikin(void)
{
    return &DAIKIN;
}
