// SPDX-License-Identifier: GPL-3.0-or-later
//
// Discovery replies, unit identifiers and the cfg object.

#include "daikin_disc.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "daikin_kv.h"

static const char *const PROTO_KEYS[] = {"", "dsiot", "brp069", "airbase", "brp072c", "skyfi"};
static const char *const PROTO_LABELS[] = {"", "DSIOT", "BRP069", "AIRBASE", "BRP072C", "SKYFI"};

const char *dk_proto_key(dk_proto_t p)
{
    return (unsigned)p <= DK_PROTO_SKYFI ? PROTO_KEYS[p] : "";
}

const char *dk_proto_label(dk_proto_t p)
{
    return (unsigned)p <= DK_PROTO_SKYFI ? PROTO_LABELS[p] : "";
}

dk_proto_t dk_proto_from_key(const char *key)
{
    for (int i = DK_PROTO_DSIOT; key && i <= DK_PROTO_SKYFI; i++) {
        if (strcmp(key, PROTO_KEYS[i]) == 0) {
            return (dk_proto_t)i;
        }
    }
    return DK_PROTO_NONE;
}

uint16_t dk_proto_default_port(dk_proto_t p)
{
    switch (p) {
    case DK_PROTO_BRP072C:
        return 443;
    case DK_PROTO_SKYFI:
        return 2000;
    default:
        return 80;
    }
}

// Adapters below this firmware with protocol=DGC have no local API.
#define LOCAL_API_MAJOR 2
#define LOCAL_API_MINOR 8

bool dk_cloud_only(const char *protocol, const char *ver, const char *en_secure)
{
    if (!protocol || strcmp(protocol, "DGC") != 0 || (en_secure && strcmp(en_secure, "1") == 0) || !ver) {
        return false;
    }
    char *end;
    long major = strtol(ver, &end, 10);
    if (end == ver || *end != '_') {
        return false;
    }
    const char *m = end + 1;
    long minor = strtol(m, &end, 10);
    if (end == m) {
        return false;
    }
    return major < LOCAL_API_MAJOR || (major == LOCAL_API_MAJOR && minor < LOCAL_API_MINOR);
}

bool dk_no_local_api(const dk_seen_t *seen)
{
    return seen->dsiot == 404 && seen->brp == 404 && seen->airbase == 404;
}

bool dk_mac_norm(const char *in, char out[13])
{
    out[0] = '\0';
    if (!in) {
        return false;
    }
    int n = 0;
    for (const char *p = in; *p; p++) {
        if (*p == ':' || *p == '-' || *p == '.') {
            continue;
        }
        if (!isxdigit((unsigned char)*p) || n >= 12) {
            out[0] = '\0';
            return false;
        }
        out[n++] = (char)tolower((unsigned char)*p);
    }
    out[n] = '\0';
    if (n != 12) {
        out[0] = '\0';
        return false;
    }
    return true;
}

void dk_mac_colons(const char *mac12, char out[KB_MAC_LEN])
{
    if (!mac12 || strlen(mac12) != 12) {
        out[0] = '\0';
        return;
    }
    int n = 0;
    for (int i = 0; i < 12; i += 2) {
        if (i) {
            out[n++] = ':';
        }
        out[n++] = mac12[i];
        out[n++] = mac12[i + 1];
    }
    out[n] = '\0';
}

void dk_firmware(const char *ver, char *out, size_t cap)
{
    dk_utf8_copy(out, cap, ver ? ver : "");
    for (char *p = out; *p; p++) {
        if (*p == '_') {
            *p = '.';
        }
    }
}

void dk_unit_id_mac(const char *mac12, char *out, size_t cap)
{
    snprintf(out, cap, "daikin:%s", mac12);
}

void dk_unit_id_skyfi(const char *host, uint16_t port, char *out, size_t cap)
{
    int n = snprintf(out, cap, "daikin:skyfi-");
    if (n < 0 || (size_t)n >= cap) {
        return;
    }
    size_t i = (size_t)n;
    for (const char *p = host; p && *p && i + 1 < cap; p++) {
        char c = (char)tolower((unsigned char)*p);
        out[i++] = isalnum((unsigned char)c) ? c : '-';
    }
    out[i] = '\0';
    if (port && port != dk_proto_default_port(DK_PROTO_SKYFI)) {
        snprintf(out + i, cap - i, "-%u", (unsigned)port);
    }
}

bool dk_split_address(const char *address, char *host, size_t host_cap, uint16_t *port)
{
    *port = 0;
    if (!address || !host_cap) {
        return false;
    }
    while (*address == ' ') {
        address++;
    }
    const char *colon;
    const char *end;
    if (*address == '[') {
        const char *close = strchr(address, ']');
        if (!close) {
            return false;
        }
        address++;
        end = close;
        colon = close[1] == ':' ? close + 1 : NULL;
    } else {
        colon = strchr(address, ':');
        // A bare IPv6 address has several colons and no port.
        if (colon && strchr(colon + 1, ':')) {
            colon = NULL;
        }
        end = colon ? colon : address + strlen(address);
    }
    while (end > address && end[-1] == ' ') {
        end--;
    }
    size_t len = (size_t)(end - address);
    if (len == 0 || len >= host_cap) {
        return false;
    }
    memcpy(host, address, len);
    host[len] = '\0';
    if (colon) {
        char *e;
        long p = strtol(colon + 1, &e, 10);
        if (e == colon + 1 || p <= 0 || p > 65535) {
            return false;
        }
        *port = (uint16_t)p;
    }
    return true;
}

void dk_default_name(const char *mac12, char *out, size_t cap)
{
    size_t n = mac12 ? strlen(mac12) : 0;
    if (n >= 4) {
        snprintf(out, cap, "Daikin %c%c%c%c", toupper((unsigned char)mac12[n - 4]), toupper((unsigned char)mac12[n - 3]),
                 toupper((unsigned char)mac12[n - 2]), toupper((unsigned char)mac12[n - 1]));
    } else {
        snprintf(out, cap, "Daikin");
    }
}

bool dk_basic_parse(const char *text, size_t len, dk_basic_t *out)
{
    memset(out, 0, sizeof(*out));
    char *body = malloc(len + 1);
    if (!body) {
        return false;
    }
    memcpy(body, text, len);
    body[len] = '\0';
    dk_kv_t kv;
    dk_kv_parse(body, ',', &kv);
    out->ok = dk_kv_is(&kv, "ret", "OK");
    dk_mac_norm(dk_kv_get(&kv, "mac"), out->mac);
    const char *name = dk_kv_get(&kv, "name");
    if (name) {
        dk_url_decode(name, out->name, sizeof(out->name));
    }
    dk_firmware(dk_kv_get(&kv, "ver"), out->firmware, sizeof(out->firmware));
    out->secure = dk_kv_is(&kv, "en_secure", "1");
    out->cloud_only = dk_cloud_only(dk_kv_get(&kv, "protocol"), dk_kv_get(&kv, "ver"), dk_kv_get(&kv, "en_secure"));
    const char *led = dk_kv_get(&kv, "led");
    out->led_known = led != NULL;
    out->led_on = led && strcmp(led, "1") == 0;
    free(body);
    return out->ok;
}

// ---- cfg ---------------------------------------------------------------------

bool dk_key_valid(const char *s)
{
    if (!s || strlen(s) != DK_KEY_DIGITS) {
        return false;
    }
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
    }
    return true;
}

static const char *cfg_str(const cJSON *cfg, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(cfg, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

bool dk_cfg_runs_reduced(const dk_cfg_t *c)
{
    if (c->proto_stored) {
        return c->proto == DK_PROTO_DSIOT;
    }
    return !c->key[0] && !c->pass[0];
}

bool dk_cfg_read(const cJSON *cfg, dk_cfg_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!cJSON_IsObject(cfg)) {
        return false;
    }
    const char *ip = cfg_str(cfg, "ip");
    if (!ip || !ip[0] || strlen(ip) >= sizeof(out->ip)) {
        return false;
    }
    strcpy(out->ip, ip);
    const cJSON *port = cJSON_GetObjectItemCaseSensitive(cfg, "port");
    if (cJSON_IsNumber(port) && port->valuedouble >= 1 && port->valuedouble <= 65535) {
        out->port = (uint16_t)port->valuedouble;
    }
    const cJSON *proto = cJSON_GetObjectItemCaseSensitive(cfg, "proto");
    out->proto_stored = proto != NULL;
    out->proto = dk_proto_from_key(cJSON_IsString(proto) ? proto->valuestring : NULL);
    const char *key = cfg_str(cfg, "key");
    if (key && strlen(key) < sizeof(out->key)) {
        strcpy(out->key, key);
    }
    const char *pass = cfg_str(cfg, "pass");
    if (pass && strlen(pass) < sizeof(out->pass)) {
        strcpy(out->pass, pass);
    }
    out->whole = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "whole"));
    return true;
}

static void cfg_put(cJSON *cfg, const char *key, cJSON *item)
{
    if (!item) {
        return;
    }
    // Either can fail only for memory, and then the item isn't taken.
    bool taken = cJSON_GetObjectItemCaseSensitive(cfg, key) ? cJSON_ReplaceItemInObjectCaseSensitive(cfg, key, item)
                                                           : cJSON_AddItemToObject(cfg, key, item);
    if (!taken) {
        cJSON_Delete(item);
    }
}

void dk_cfg_set_str(cJSON *cfg, const char *key, const char *value)
{
    if (cJSON_IsObject(cfg)) {
        cfg_put(cfg, key, cJSON_CreateString(value ? value : ""));
    }
}

void dk_cfg_set_num(cJSON *cfg, const char *key, double value)
{
    if (cJSON_IsObject(cfg)) {
        cfg_put(cfg, key, cJSON_CreateNumber(value));
    }
}

void dk_cfg_set_bool(cJSON *cfg, const char *key, bool value)
{
    if (cJSON_IsObject(cfg)) {
        cfg_put(cfg, key, cJSON_CreateBool(value));
    }
}

cJSON *dk_cfg_new(const char *ip, uint16_t port, dk_proto_t proto)
{
    cJSON *cfg = cJSON_CreateObject();
    if (!cfg) {
        return NULL;
    }
    dk_cfg_set_str(cfg, "ip", ip);
    if (port && port != dk_proto_default_port(proto)) {
        dk_cfg_set_num(cfg, "port", port);
    }
    if (proto != DK_PROTO_NONE) {
        dk_cfg_set_str(cfg, "proto", dk_proto_key(proto));
    }
    return cfg;
}
