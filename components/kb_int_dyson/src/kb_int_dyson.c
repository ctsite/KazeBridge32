// SPDX-License-Identifier: GPL-3.0-or-later
//
// Dyson fans, purifiers and Hot+Cool heaters (docs/dyson-protocols.md).
//
// The account is needed once: signing in (with a code Dyson emails) reads
// the device list and each unit's local MQTT password, and the bridge keeps
// those, not the account password. Units are then reached only on the local
// network, each over one MQTT connection that stays open: the unit pushes
// every change, and the bridge asks for the sensors every 30 s.

#include "kb_int_dyson.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include "dyson_proto.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "kb_core.h"
#include "kb_crypto.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "mdns.h"

static const char *TAG = "poll";
static const char *TAG_CLOUD = "cloud";

#define API_HOST "appapi.cp.dyson.com"
// Dyson's accounts outside mainland China share one service, but each
// request names the country the account was registered in, which the
// person picks at sign-in (docs/dyson-protocols.md). Mainland China's
// accounts use another service and a phone number, so CN isn't offered.
#define DY_REGIONS                                                                                              \
    "AE,AT,AU,BE,CA,CH,CZ,DE,DK,ES,FI,FR,GB,HK,HR,HU,ID,IE,IL,IN,IT,JP,KR,LT,MX,MY,NL,NO,NZ,PH,PL,PT,RO,SA,SE," \
    "SG,SI,TH,TR,TW,US"
#define HTTP_TIMEOUT_MS 15000
#define MANIFEST_MAX (48 * 1024)
#define CODE_VALID_US (20LL * 60 * 1000000)
// Dyson's service answers too many code requests with HTTP 429 for some
// minutes; the Cloudflare in front of it answers too many code checks with
// HTTP 429 (its error 1015) for an hour or more; and the service locks an
// account after a few wrong passwords, answering HTTP 401 even to the
// right one. Each try lengthens these, so the bridge pauses Dyson sign-in
// by itself: an hour after a 429 at the code check, 15 minutes after one
// before it or after two refused codes in a row. Kept in RAM only.
#define PAUSE_AFTER_429_US (15LL * 60 * 1000000)
#define PAUSE_AFTER_CHECK_429_US (60LL * 60 * 1000000)
#define PAUSE_AFTER_REFUSALS_US (15LL * 60 * 1000000)
#define REFUSALS_BEFORE_PAUSE 2

// Each unit keeps a TCP connection open, so a bridge runs a few of them at
// most: sockets are shared with the web pages, HomeKit, MQTT and the
// accounts (docs/roadmap.md, "Dyson on a bridge").
#define MAX_UNITS 4
#define POLL_MS 10000
#define IO_MS 5000
#define ENV_EVERY_US (30LL * 1000000)
#define STATE_EVERY_US (300LL * 1000000)
#define PING_AFTER_US (45LL * 1000000)
#define SILENT_US (20LL * 1000000) // a ping unanswered for this long: the unit is gone
// After a failed connection the next waits 10 s, doubling up to 5 min: some
// models keep dead connections until they refuse new ones.
#define RETRY_FIRST_US (10LL * 1000000)
#define RETRY_MAX_US (300LL * 1000000)
#define KEEPALIVE_S 60
#define RX_CAP 4096
#define TX_CAP 768
#define MDNS_MS 2500

typedef struct {
    kb_unit_t *unit;
    cJSON *cfg;
    const dy_product_t *prod;
    char serial[DY_SERIAL_LEN];
    char root[DY_ROOT_LEN];
    char ip[KB_IP_LEN];
    int sock;
    uint8_t *rx;
    size_t rx_len;
    dy_stat_t stat;
    int64_t last_tx_us, env_at_us, state_at_us;
    int64_t last_rx_us;     // when the unit last said anything
    int64_t unanswered_us;  // when a ping went out that nothing followed, or 0
    int fails;
    int connack;            // the last CONNACK's return code, -1 before one
    int64_t retry_at_us;    // no new connection before this
    bool refused;           // the unit refused the password whose hash is below
    uint32_t refused_hash;
    char why[KB_ERR_LEN];   // why the last connection failed, shown while waiting
} dy_unit_t;

static atomic_int s_units;   // units opened, against MAX_UNITS; their tasks open and close them
static char *s_challenge;    // the sign-in waiting for its emailed code
static char s_challenge_user[96];
static char s_challenge_region[4];
static int64_t s_challenge_at;
static int64_t s_pause_until; // no sign-in request before this (now_us), or 0
static int s_refusals;        // codes refused in a row

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static const char *cfg_str(const cJSON *cfg, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, key));
    return s ? s : "";
}

static void wipe_free(char *p)
{
    if (p) {
        memset(p, 0, strlen(p));
        free(p);
    }
}

// ---- Account ------------------------------------------------------------------------

static esp_err_t https(const char *method, const char *path, const char *body, const char *bearer, int *status,
                       char **out, size_t max_resp)
{
    char url[192];
    if (snprintf(url, sizeof(url), "https://" API_HOST "%s", path) >= (int)sizeof(url)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!kb_core_tls_acquire(30000)) {
        return ESP_ERR_TIMEOUT;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = !strcmp(method, "POST") ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 1024,
        .buffer_size_tx = 2048,
        .disable_auto_redirect = true,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    esp_err_t err = c ? ESP_OK : ESP_ERR_NO_MEM;
    char *auth = NULL;
    if (c) {
        esp_http_client_set_header(c, "User-Agent", "android client");
        esp_http_client_set_header(c, "Accept", "application/json");
        if (body) {
            esp_http_client_set_header(c, "Content-Type", "application/json");
        }
        if (bearer) {
            size_t n = strlen(bearer) + 8;
            auth = malloc(n);
            if (!auth) {
                err = ESP_ERR_NO_MEM;
            } else {
                snprintf(auth, n, "Bearer %s", bearer);
                esp_http_client_set_header(c, "Authorization", auth);
            }
        }
    }
    int len = body ? (int)strlen(body) : 0;
    if (err == ESP_OK) {
        err = esp_http_client_open(c, len);
    }
    for (int sent = 0; err == ESP_OK && sent < len;) {
        int n = esp_http_client_write(c, body + sent, len - sent);
        if (n <= 0) {
            err = ESP_FAIL;
        } else {
            sent += n;
        }
    }
    int64_t clen = err == ESP_OK ? esp_http_client_fetch_headers(c) : -1;
    if (err == ESP_OK && clen < 0) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && clen > (int64_t)max_resp) {
        err = ESP_ERR_INVALID_SIZE;
    }
    size_t cap = clen > 0 ? (size_t)clen + 1 : 2048, got = 0;
    char *buf = NULL;
    if (err == ESP_OK) {
        buf = heap_caps_malloc_prefer(cap, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
        err = buf ? ESP_OK : ESP_ERR_NO_MEM;
    }
    while (err == ESP_OK) {
        if (clen > 0 && got >= (size_t)clen) {
            break;
        }
        if (got + 1 >= cap) {
            if (cap > max_resp) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            size_t ncap = cap * 2 > max_resp + 1 ? max_resp + 1 : cap * 2;
            char *nb = heap_caps_realloc_prefer(buf, ncap, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
            if (!nb) {
                err = ESP_ERR_NO_MEM;
                break;
            }
            buf = nb;
            cap = ncap;
        }
        int n = esp_http_client_read(c, buf + got, (int)(cap - 1 - got));
        if (n < 0) {
            err = ESP_FAIL;
        } else if (n == 0) {
            break;
        } else {
            got += (size_t)n;
        }
    }
    if (err == ESP_OK) {
        *status = esp_http_client_get_status_code(c);
        buf[got] = '\0';
        *out = buf;
        buf = NULL;
    }
    free(buf);
    wipe_free(auth);
    if (c) {
        esp_http_client_cleanup(c);
    }
    kb_core_tls_release();
    return err;
}

static esp_err_t post_json(const char *path, cJSON *body, int *status, char **out)
{
    char *b = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!b) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = https("POST", path, b, NULL, status, out, 4096);
    wipe_free(b);
    return e;
}

// The local MQTT password: localBrokerCredentials is AES-256-CBC with a
// fixed key of the bytes 1..32 and a zero IV, then JSON.
static bool decrypt_cred(const char *b64, char *pass, size_t pass_len)
{
    size_t n = 0, cap = strlen(b64);
    unsigned char *raw = malloc(cap + 1);
    unsigned char *plain = malloc(cap + 1);
    bool ok = raw && plain && kb_base64_decode(raw, cap, &n, b64, strlen(b64)) &&
              n >= 16 && n % 16 == 0;
    if (ok) {
        unsigned char key[32], iv[16] = {0};
        for (int i = 0; i < 32; i++) {
            key[i] = (unsigned char)(i + 1);
        }
        ok = kb_aes_cbc(false, key, sizeof(key), iv, raw, n, plain);
    }
    if (ok) {
        unsigned pad = plain[n - 1];
        ok = pad >= 1 && pad <= 16 && pad <= n;
        if (ok) {
            n -= pad;
        }
    }
    ok = ok && dy_cred_password((const char *)plain, n, pass, pass_len);
    if (raw) {
        memset(raw, 0, cap + 1);
    }
    if (plain) {
        memset(plain, 0, cap + 1);
    }
    free(raw);
    free(plain);
    return ok;
}

// What the account document keeps of each device: serial, name, topic
// root, model, category, firmware and, for those reached locally, the
// password.
static void keep_device(const dy_device_t *d, void *ctx)
{
    cJSON *list = ctx;
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return;
    }
    cJSON_AddStringToObject(o, "s", d->serial);
    cJSON_AddStringToObject(o, "n", d->name);
    cJSON_AddStringToObject(o, "r", d->root);
    cJSON_AddStringToObject(o, "m", d->model);
    if (d->category[0]) {
        cJSON_AddStringToObject(o, "c", d->category);
    }
    cJSON_AddStringToObject(o, "f", d->firmware);
    char pass[DY_PASS_LEN];
    if (d->cred[0] && decrypt_cred(d->cred, pass, sizeof(pass))) {
        cJSON_AddStringToObject(o, "p", pass);
        memset(pass, 0, sizeof(pass));
    }
    cJSON_AddItemToArray(list, o);
}

static void forget_challenge(void)
{
    wipe_free(s_challenge);
    s_challenge = NULL;
    s_challenge_user[0] = '\0';
}

static void pause_sign_in(int64_t for_us)
{
    s_pause_until = now_us() + for_us;
    s_refusals = 0;
    forget_challenge();
}

// The service answered HTTP 429 at `step`; `check` is the code check.
static esp_err_t too_many(const char *step, bool check, char *err, size_t err_len)
{
    pause_sign_in(check ? PAUSE_AFTER_CHECK_429_US : PAUSE_AFTER_429_US);
    snprintf(err, err_len, "too many tries (HTTP 429 at %s); sign-in paused for %d min", step, check ? 60 : 15);
    return KB_ACCOUNT_TOO_MANY;
}

static esp_err_t ask_code(const char *user, const char *region, char *err, size_t err_len)
{
    int st = 0;
    char *r = NULL;
    char path[96];
    // The service answers API calls only after this one, from each address.
    esp_err_t e = https("GET", "/v1/provisioningservice/application/Android/version", NULL, NULL, &st, &r, 256);
    free(r);
    r = NULL;
    if (e == ESP_OK && st != 200) {
        if (st == 429) {
            return too_many("version check", false, err, err_len);
        }
        snprintf(err, err_len, "version check: HTTP %d", st);
        return ESP_FAIL;
    }
    cJSON *b = cJSON_CreateObject();
    cJSON_AddStringToObject(b, "email", user);
    if (e == ESP_OK) {
        snprintf(path, sizeof(path), "/v3/userregistration/email/userstatus?country=%s", region);
        e = post_json(path, b, &st, &r);
    } else {
        cJSON_Delete(b);
    }
    if (e == ESP_OK) {
        cJSON *o = cJSON_Parse(r);
        const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "accountStatus"));
        if (st == 429) {
            e = too_many("account status", false, err, err_len);
        } else if (st != 200) {
            snprintf(err, err_len, "account status: HTTP %d", st);
            e = ESP_FAIL;
        } else if (!s || strcmp(s, "ACTIVE") != 0) {
            snprintf(err, err_len, "no active account for this address");
            e = ESP_ERR_INVALID_ARG;
        }
        // How the service signs this account in ("EMAIL_PWD_2FA" is the
        // password and an emailed code); logged, as another way would
        // explain a refused code.
        const char *how = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "authenticationMethod"));
        ESP_LOGI(TAG_CLOUD, "Dyson account in %s: %s, %s", region, s ? s : "no status", how ? how : "no method");
        cJSON_Delete(o);
    }
    free(r);
    r = NULL;
    if (e != ESP_OK) {
        return e;
    }
    b = cJSON_CreateObject();
    cJSON_AddStringToObject(b, "email", user);
    snprintf(path, sizeof(path), "/v3/userregistration/email/auth?country=%s&culture=en-US", region);
    e = post_json(path, b, &st, &r);
    if (e == ESP_OK) {
        cJSON *o = cJSON_Parse(r);
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "challengeId"));
        if (st == 429) {
            e = too_many("code request", false, err, err_len);
        } else if (st != 200 || !id) {
            snprintf(err, err_len, "code request: HTTP %d", st);
            e = ESP_FAIL;
        } else {
            forget_challenge();
            s_challenge = strdup(id);
            strlcpy(s_challenge_user, user, sizeof(s_challenge_user));
            strlcpy(s_challenge_region, region, sizeof(s_challenge_region));
            s_challenge_at = now_us();
            e = s_challenge ? KB_ACCOUNT_CODE_SENT : ESP_ERR_NO_MEM;
        }
        cJSON_Delete(o);
    }
    free(r);
    return e;
}

static esp_err_t dyson_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                               size_t err_len)
{
    const char *region = cfg_str(doc, "region");
    if (strlen(region) != 2) {
        snprintf(err, err_len, "no country chosen");
        return ESP_FAIL;
    }
    int64_t left = s_pause_until ? s_pause_until - now_us() : 0;
    if (left > 0) {
        snprintf(err, err_len, "sign-in paused after too many tries; %d min left", (int)((left + 59999999) / 60000000));
        return KB_ACCOUNT_TOO_MANY;
    }
    s_pause_until = 0;
    if (!code) {
        // Never asked for twice by itself: Dyson stops sending codes to an
        // address that asks too often.
        return ask_code(user, region, err, err_len);
    }
    if (!s_challenge || strcasecmp(s_challenge_user, user) != 0 || strcmp(s_challenge_region, region) != 0 ||
        now_us() - s_challenge_at > CODE_VALID_US) {
        // Too old, or sent before a restart: not the password's fault.
        snprintf(err, err_len, "no code was sent for this sign-in; send a new one");
        return KB_ACCOUNT_CODE_EXPIRED;
    }
    cJSON *b = cJSON_CreateObject();
    cJSON_AddStringToObject(b, "email", user);
    cJSON_AddStringToObject(b, "password", password);
    cJSON_AddStringToObject(b, "challengeId", s_challenge);
    cJSON_AddStringToObject(b, "otpCode", code);
    int st = 0;
    char *r = NULL;
    // The country goes on this request too, as the Homebridge plugin sends
    // it.
    char path[64];
    snprintf(path, sizeof(path), "/v3/userregistration/email/verify?country=%s", region);
    esp_err_t e = post_json(path, b, &st, &r);
    char *token = NULL;
    if (e == ESP_OK && st != 200 && r) {
        // The service's own words, for the log (no secret comes back).
        ESP_LOGW(TAG_CLOUD, "Dyson sign-in: HTTP %d %.120s", st, r);
    }
    if (e == ESP_OK) {
        cJSON *o = cJSON_Parse(r);
        const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "token"));
        if (st == 429) {
            e = too_many("code check", true, err, err_len);
        } else if (st == 400 || st == 401 || st == 403) {
            // The same answer for a wrong code, a wrong password and a
            // locked account.
            snprintf(err, err_len, "code or password rejected (HTTP %d)", st);
            e = ESP_ERR_INVALID_ARG;
            if (++s_refusals >= REFUSALS_BEFORE_PAUSE) {
                pause_sign_in(PAUSE_AFTER_REFUSALS_US);
                snprintf(err, err_len, "code or password rejected (HTTP %d) twice; sign-in paused for 15 min", st);
            }
        } else if (st != 200 || !t) {
            snprintf(err, err_len, "sign-in: HTTP %d", st);
            e = ESP_FAIL;
        } else {
            token = strdup(t);
            e = token ? ESP_OK : ESP_ERR_NO_MEM;
        }
        cJSON_Delete(o);
    }
    wipe_free(r);
    r = NULL;
    if (e != ESP_OK) {
        return e;
    }
    forget_challenge();
    s_refusals = 0;
    e = https("GET", "/v3/manifest", NULL, token, &st, &r, MANIFEST_MAX);
    wipe_free(token);
    if (e == ESP_OK && st != 200) {
        snprintf(err, err_len, "device list: HTTP %d", st);
        e = ESP_FAIL;
    }
    if (e == ESP_OK) {
        cJSON *list = cJSON_AddArrayToObject(doc, "devices");
        int n = list ? dy_manifest_parse(r, keep_device, list) : 0;
        ESP_LOGI(TAG_CLOUD, "Dyson account lists %d device(s)", n);
        e = list ? ESP_OK : ESP_ERR_NO_MEM;
    } else if (e == ESP_ERR_INVALID_SIZE) {
        snprintf(err, err_len, "device list larger than %d KB", MANIFEST_MAX / 1024);
    }
    wipe_free(r);
    return e;
}

static esp_err_t dyson_start(cJSON *doc)
{
    // Nothing stays connected to Dyson's service.
    kb_core_account_set_state(DY_INTEGRATION_ID, KB_ACCOUNT_CONNECTED, NULL);
    return ESP_OK;
}

static void dyson_stop(void)
{
}

// The account's entry for a serial, a copy the caller frees; NULL when the
// account doesn't list it.
static cJSON *account_device(const char *serial)
{
    cJSON *doc = kb_core_account_doc(DY_INTEGRATION_ID);
    cJSON *found = NULL, *d;
    cJSON_ArrayForEach(d, cJSON_GetObjectItemCaseSensitive(doc, "devices"))
    {
        if (!strcmp(cfg_str(d, "s"), serial)) {
            found = cJSON_Duplicate(d, true);
            break;
        }
    }
    cJSON_Delete(doc);
    return found;
}

// ---- Local MQTT -------------------------------------------------------------------

static void stamp(char *out, size_t n)
{
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, n, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static bool resolve(dy_unit_t *u)
{
    // The unit names itself <serial>.local.
    esp_ip4_addr_t a = {0};
    if (mdns_query_a(u->serial, MDNS_MS, &a) != ESP_OK || !a.addr) {
        return false;
    }
    char ip[KB_IP_LEN];
    snprintf(ip, sizeof(ip), IPSTR, IP2STR(&a));
    if (strcmp(ip, u->ip) != 0) {
        ESP_LOGI(TAG, "%s: found at %s", kb_unit_id(u->unit), ip);
        strlcpy(u->ip, ip, sizeof(u->ip));
        cJSON_DeleteItemFromObjectCaseSensitive(u->cfg, "ip");
        cJSON_AddStringToObject(u->cfg, "ip", ip);
        kb_unit_save_cfg(u->unit);
        kb_unit_set_info(u->unit, u->ip, NULL, NULL, NULL, NULL);
    }
    return true;
}

static void drop(dy_unit_t *u, bool polite)
{
    if (u->sock >= 0) {
        if (polite) {
            uint8_t b[2];
            send(u->sock, b, dy_mq_disconnect(b, sizeof(b)), 0);
        }
        shutdown(u->sock, SHUT_RDWR);
        close(u->sock);
        u->sock = -1;
    }
    u->rx_len = 0;
}

static int tcp_open(const char *ip, uint16_t port)
{
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons(port)};
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) {
        return -1;
    }
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) {
        return -1;
    }
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int r = connect(s, (struct sockaddr *)&sa, sizeof(sa));
    if (r < 0 && errno == EINPROGRESS) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        struct timeval tv = {.tv_sec = IO_MS / 1000};
        int err = 0;
        socklen_t el = sizeof(err);
        r = select(s + 1, NULL, &w, NULL, &tv) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && !err ? 0 : -1;
    }
    if (r < 0) {
        close(s);
        return -1;
    }
    fcntl(s, F_SETFL, fl & ~O_NONBLOCK);
    struct timeval tv = {.tv_sec = IO_MS / 1000};
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return s;
}

static bool tx(dy_unit_t *u, const uint8_t *b, size_t n)
{
    if (!n || send(u->sock, b, n, 0) != (ssize_t)n) {
        return false;
    }
    u->last_tx_us = now_us();
    return true;
}

static bool request(dy_unit_t *u, const char *msg)
{
    char topic[DY_ROOT_LEN + DY_SERIAL_LEN + 12], t[24];
    snprintf(topic, sizeof(topic), "%s/%s/command", u->root, u->serial);
    stamp(t, sizeof(t));
    char *m = dy_message(msg, t, NULL);
    uint8_t b[TX_CAP];
    bool ok = m && tx(u, b, dy_mq_publish(b, sizeof(b), topic, m, strlen(m)));
    free(m);
    return ok;
}

// Read what arrived within wait_ms (0: only what is there), handling each
// packet. *types_seen gets a bit per packet type, as one read can bring
// several; false when the connection is gone.
static bool pump(dy_unit_t *u, uint32_t wait_ms, uint16_t *types_seen)
{
    int64_t until = now_us() + (int64_t)wait_ms * 1000;
    for (;;) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(u->sock, &r);
        int64_t left = until - now_us();
        struct timeval tv = {.tv_sec = left > 0 ? left / 1000000 : 0, .tv_usec = left > 0 ? left % 1000000 : 0};
        int s = select(u->sock + 1, &r, NULL, NULL, &tv);
        if (s < 0) {
            return false;
        }
        if (s == 0) {
            return true;
        }
        int n = recv(u->sock, u->rx + u->rx_len, RX_CAP - u->rx_len, 0);
        if (n <= 0) {
            return false;
        }
        u->last_rx_us = now_us();
        u->unanswered_us = 0;
        u->rx_len += (size_t)n;
        for (;;) {
            uint8_t type;
            size_t total, body;
            int f = dy_mq_frame(u->rx, u->rx_len, &type, &total, &body);
            if (f < 0 || (f == 0 && u->rx_len == RX_CAP)) {
                ESP_LOGW(TAG, "%s: message larger than %d bytes", kb_unit_id(u->unit), RX_CAP);
                return false;
            }
            if (f == 0) {
                break;
            }
            if (type == DY_MQ_CONNACK && total - body >= 2) {
                u->connack = u->rx[body + 1];
            }
            if (type == DY_MQ_PUBLISH) {
                const char *topic, *payload;
                size_t tl, pl;
                if (dy_mq_publish_parse(u->rx, u->rx + body, total - body, &topic, &tl, &payload, &pl)) {
                    dy_parse(payload, pl, &u->stat);
                }
            }
            if (types_seen) {
                *types_seen |= (uint16_t)(1u << type);
            }
            memmove(u->rx, u->rx + total, u->rx_len - total);
            u->rx_len -= total;
        }
        if (until - now_us() <= 0) {
            return true;
        }
    }
}

// Waits for one packet type, handling the others meanwhile.
static bool await(dy_unit_t *u, uint8_t want)
{
    int64_t until = now_us() + IO_MS * 1000LL;
    while (now_us() < until) {
        uint16_t seen = 0;
        if (!pump(u, 250, &seen)) {
            return false;
        }
        if (seen & (1u << want)) {
            return true;
        }
    }
    return false;
}

// FNV-1a, to tell a new password from one the unit refused.
static uint32_t text_hash(const char *t)
{
    uint32_t h = 2166136261u;
    for (; *t; t++) {
        h = (h ^ (uint8_t)*t) * 16777619u;
    }
    return h;
}

// What the unit is, for the page and the home apps. The account's list says
// it best; the type's usual model stands in for a missing one. The firmware
// is the one the list had, as units don't report theirs.
static void take_details(dy_unit_t *u, const cJSON *d)
{
    const char *model = cfg_str(d, "m"), *fw = cfg_str(d, "f");
    kb_unit_set_info(u->unit, NULL, NULL, DY_PROTOCOL, fw[0] ? fw : NULL,
                     model[0]  ? model
                     : u->prod ? u->prod->model
                               : NULL);
    kb_unit_set_identity(u->unit, NULL, dy_product_name(u->prod), u->serial);
}

static esp_err_t connect_unit(dy_unit_t *u, char *err, size_t err_len)
{
    cJSON *d = account_device(u->serial);
    if (d) {
        take_details(u, d); // a new sign-in may have brought a new list
    }
    const char *pass = cfg_str(d, "p");
    if (!pass[0]) {
        cJSON_Delete(d);
        snprintf(err, err_len, "Sign in to Dyson again: the account doesn't list this unit");
        return ESP_ERR_INVALID_STATE;
    }
    // A refused password stays refused: wait for a new one from a sign-in.
    uint32_t pass_hash = text_hash(pass);
    if (u->refused && pass_hash == u->refused_hash) {
        cJSON_Delete(d);
        snprintf(err, err_len, "The unit refused its password; sign in to Dyson again");
        return ESP_ERR_INVALID_STATE;
    }
    u->refused = false;
    if (!u->ip[0] || u->fails >= 2) {
        resolve(u);
    }
    if (!u->ip[0]) {
        cJSON_Delete(d);
        snprintf(err, err_len, "Not found on the network");
        return ESP_ERR_NOT_FOUND;
    }
    u->sock = tcp_open(u->ip, DY_PORT);
    if (u->sock < 0) {
        cJSON_Delete(d);
        snprintf(err, err_len, "No answer from %s", u->ip);
        return ESP_ERR_TIMEOUT;
    }
    // One client id per bridge: the unit drops a connection it still holds
    // for this id when a new one arrives, rather than keeping both.
    char id[24];
    snprintf(id, sizeof(id), "kb32-%s", kb_core_bridge_mac_hex());
    uint8_t b[TX_CAP];
    size_t n = dy_mq_connect(b, sizeof(b), id, u->serial, pass, KEEPALIVE_S);
    cJSON_Delete(d);
    u->connack = -1;
    bool ok = tx(u, b, n);
    memset(b, 0, sizeof(b));
    ok = ok && await(u, DY_MQ_CONNACK);
    if (!ok || u->connack != 0) {
        drop(u, false);
        // 4 and 5: user name or password refused.
        if (u->connack == 4 || u->connack == 5) {
            u->refused = true;
            u->refused_hash = pass_hash;
            snprintf(err, err_len, "The unit refused its password; sign in to Dyson again");
            return ESP_ERR_INVALID_STATE;
        }
        snprintf(err, err_len, u->connack > 0 ? "The unit refused the connection (code %d)" : "No answer from the unit",
                 u->connack);
        return ESP_FAIL;
    }
    char topic[DY_ROOT_LEN + DY_SERIAL_LEN + 20];
    snprintf(topic, sizeof(topic), "%s/%s/status/current", u->root, u->serial);
    if (!tx(u, b, dy_mq_subscribe(b, sizeof(b), 1, topic)) || !await(u, DY_MQ_SUBACK) ||
        !request(u, "REQUEST-CURRENT-STATE") || !request(u, "REQUEST-PRODUCT-ENVIRONMENT-CURRENT-SENSOR-DATA")) {
        drop(u, false);
        snprintf(err, err_len, "The unit stopped answering");
        return ESP_FAIL;
    }
    u->env_at_us = u->state_at_us = now_us();
    u->unanswered_us = 0;
    // The first answers decide the unit's capabilities: wait for both.
    int64_t until = now_us() + IO_MS * 1000LL;
    while ((!u->stat.have_state || !u->stat.have_env) && now_us() < until) {
        if (!pump(u, 250, NULL)) {
            drop(u, false);
            snprintf(err, err_len, "The unit closed the connection");
            return ESP_FAIL;
        }
    }
    ESP_LOGI(TAG, "%s: connected", kb_unit_id(u->unit));
    return ESP_OK;
}

// ---- kb_integration_t ---------------------------------------------------------

static esp_err_t dyson_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        kb_unit_set_unsupported(unit, "needs_full");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (s_units >= MAX_UNITS) {
        kb_unit_set_error(unit, "At most %d Dyson units run on one bridge", MAX_UNITS);
        return ESP_ERR_NO_MEM;
    }
    dy_unit_t *u = calloc(1, sizeof(*u));
    uint8_t *rx = heap_caps_malloc_prefer(RX_CAP, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
    if (!u || !rx) {
        free(u);
        free(rx);
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    u->cfg = cfg;
    u->rx = rx;
    u->sock = -1;
    strlcpy(u->serial, kb_unit_local_id(unit), sizeof(u->serial));
    strlcpy(u->root, cfg_str(cfg, "root"), sizeof(u->root));
    strlcpy(u->ip, cfg_str(cfg, "ip"), sizeof(u->ip));
    u->prod = dy_product(u->root);
    dy_stat_init(&u->stat);
    s_units++;
    kb_unit_set_gap(unit, 300);
    kb_unit_set_info(unit, u->ip[0] ? u->ip : NULL, NULL, NULL, NULL, NULL);
    cJSON *d = account_device(u->serial);
    take_details(u, d);
    cJSON_Delete(d);
    *drv = u;
    return ESP_OK;
}

static void dyson_close(kb_unit_t *unit, void *drv)
{
    dy_unit_t *u = drv;
    drop(u, true);
    free(u->rx);
    free(u);
    s_units--;
}

static void retry_later(dy_unit_t *u)
{
    int64_t wait = RETRY_FIRST_US << (u->fails > 6 ? 5 : u->fails - 1);
    u->retry_at_us = now_us() + (wait < RETRY_MAX_US ? wait : RETRY_MAX_US);
}

static esp_err_t fail(dy_unit_t *u, const char *why)
{
    drop(u, false);
    u->fails++;
    if (u->fails > 1) {
        // Connected again and lost again without a good poll in between: a
        // unit that keeps dead connections must not be given one each time.
        retry_later(u);
        strlcpy(u->why, why, sizeof(u->why));
    }
    kb_unit_set_error(u->unit, "%s", why);
    return ESP_FAIL;
}

// Connect when there is no connection. While waiting to try again, the poll
// is skipped (KB_POLL_SKIPPED), so health stays as the last try left it and
// the log gets one line per try, not one per poll.
static esp_err_t ensure(dy_unit_t *u)
{
    if (u->sock >= 0) {
        return ESP_OK;
    }
    if (now_us() < u->retry_at_us) {
        kb_unit_set_error(u->unit, "%s", u->why);
        return KB_POLL_SKIPPED;
    }
    esp_err_t e = connect_unit(u, u->why, sizeof(u->why));
    if (e != ESP_OK) {
        u->fails++;
        retry_later(u);
        kb_unit_set_error(u->unit, "%s", u->why);
    } else {
        u->retry_at_us = 0;
    }
    return e;
}

static esp_err_t dyson_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    dy_unit_t *u = drv;
    esp_err_t e = ensure(u);
    if (e != ESP_OK) {
        return e;
    }
    // Changes arrived as the unit pushed them; take them, then ask for
    // what isn't pushed.
    if (!pump(u, 0, NULL)) {
        return fail(u, "The unit closed the connection");
    }
    int64_t t = now_us();
    bool asked = false;
    if (t - u->env_at_us >= ENV_EVERY_US) {
        if (!request(u, "REQUEST-PRODUCT-ENVIRONMENT-CURRENT-SENSOR-DATA")) {
            return fail(u, "The unit stopped answering");
        }
        u->env_at_us = t;
        asked = true;
    }
    if (t - u->state_at_us >= STATE_EVERY_US) {
        if (!request(u, "REQUEST-CURRENT-STATE")) {
            return fail(u, "The unit stopped answering");
        }
        u->state_at_us = t;
        asked = true;
    }
    // Sending works for many minutes after a unit lost its power, as the
    // network stack keeps trying, so silence is what tells. A ping must be
    // answered by any unit, even one that sends no readings.
    if (u->unanswered_us && t - u->unanswered_us >= SILENT_US) {
        return fail(u, "The unit stopped answering");
    }
    if (t - u->last_rx_us >= PING_AFTER_US || (!asked && t - u->last_tx_us >= PING_AFTER_US)) {
        uint8_t b[2];
        if (!tx(u, b, dy_mq_pingreq(b, sizeof(b)))) {
            return fail(u, "The unit stopped answering");
        }
        if (!u->unanswered_us) {
            u->unanswered_us = t;
        }
        asked = true;
    }
    if (asked && !pump(u, 1500, NULL)) {
        return fail(u, "The unit closed the connection");
    }
    if (!u->stat.have_state) {
        return fail(u, "No state from the unit");
    }
    u->fails = 0;
    kb_caps_t known = *caps; // from earlier starts
    dy_to_kb(&u->stat, u->prod, state, caps);
    if (!u->stat.have_env) {
        // The first readings are still to come. Without this the sensors
        // would leave the home apps and come back with the next answer.
        caps->room_temp = known.room_temp;
        caps->humidity = known.humidity;
        caps->pm25 = known.pm25;
        caps->pm10 = known.pm10;
        caps->voc = known.voc;
        caps->no2 = known.no2;
        caps->hcho = known.hcho;
    }
    kb_unit_set_via_cloud(unit, false);
    return ESP_OK;
}

static esp_err_t dyson_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    dy_unit_t *u = drv;
    esp_err_t e = ensure(u);
    if (e != ESP_OK) {
        // Waiting to connect again: the command fails with the reason.
        return e == KB_POLL_SKIPPED ? ESP_FAIL : e;
    }
    cJSON *data = dy_state_set_data(&u->stat, u->prod, change);
    if (!data) {
        return ESP_OK;
    }
    char topic[DY_ROOT_LEN + DY_SERIAL_LEN + 12], t[24];
    snprintf(topic, sizeof(topic), "%s/%s/command", u->root, u->serial);
    stamp(t, sizeof(t));
    char *m = dy_message("STATE-SET", t, data);
    uint8_t b[TX_CAP];
    bool ok = m && tx(u, b, dy_mq_publish(b, sizeof(b), topic, m, strlen(m)));
    free(m);
    if (!ok) {
        return fail(u, "The unit stopped answering");
    }
    // The unit answers with STATE-CHANGE, which the next poll reads too.
    if (!pump(u, 1000, NULL)) {
        return fail(u, "The unit closed the connection");
    }
    return ESP_OK;
}

// ---- Discovery -------------------------------------------------------------------

static void report(const char *serial, const char *root, const char *name, const char *model, const char *ip,
                   const char *pass, const char *firmware, kb_found_cb found, void *ctx)
{
    const dy_product_t *p = dy_product(root);
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.id, sizeof(c.id), DY_INTEGRATION_ID ":%s", serial);
    if (name && name[0]) {
        strlcpy(c.name, name, sizeof(c.name));
    } else {
        snprintf(c.name, sizeof(c.name), "Dyson %s", p ? p->model : root);
    }
    strlcpy(c.protocol, DY_PROTOCOL, sizeof(c.protocol));
    strlcpy(c.ip, ip ? ip : "", sizeof(c.ip));
    strlcpy(c.model, model && model[0] ? model : p ? p->model : root, sizeof(c.model));
    strlcpy(c.product, dy_product_name(p), sizeof(c.product));
    strlcpy(c.firmware, firmware ? firmware : "", sizeof(c.firmware));
    c.kind = dy_kind(p);
    if (!p) {
        c.status = KB_CAND_UNSUPPORTED;
    } else if (pass == NULL) {
        // Found on the network; the account brings its password.
        c.status = KB_CAND_NEEDS_CREDENTIAL;
        c.credential.type = KB_CRED_ACCOUNT;
    } else if (!pass[0]) {
        c.status = KB_CAND_UNSUPPORTED;
        strlcpy(c.reason, "cloud_only", sizeof(c.reason));
    } else {
        c.status = KB_CAND_READY;
        c.cfg = cJSON_CreateObject();
        cJSON_AddStringToObject(c.cfg, "root", root);
        if (ip && ip[0]) {
            cJSON_AddStringToObject(c.cfg, "ip", ip);
        }
    }
    found(&c, ctx);
}

static esp_err_t dyson_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    mdns_result_t *results = NULL;
    uint32_t q = timeout_ms / 3 < MDNS_MS ? timeout_ms / 3 : MDNS_MS;
    if (mdns_query_ptr("_dyson_mqtt", "_tcp", q, 16, &results) != ESP_OK) {
        results = NULL;
    }
    cJSON *doc = kb_core_account_doc(DY_INTEGRATION_ID);
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(doc, "devices");
    int n = 0, hidden = 0;
    // The account's devices, with the address mDNS gave where it answered.
    const cJSON *d;
    cJSON_ArrayForEach(d, list)
    {
        const char *serial = cfg_str(d, "s");
        if (!dy_listed(cfg_str(d, "c"), cfg_str(d, "r"))) {
            hidden++;
            continue;
        }
        char ip[KB_IP_LEN] = "";
        for (mdns_result_t *r = results; r; r = r->next) {
            char type[DY_ROOT_LEN], s[DY_SERIAL_LEN];
            if (r->instance_name && dy_instance_parse(r->instance_name, type, sizeof(type), s, sizeof(s)) &&
                !strcmp(s, serial)) {
                for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
                    if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&a->addr.u_addr.ip4));
                        break;
                    }
                }
            }
        }
        report(serial, cfg_str(d, "r"), cfg_str(d, "n"), cfg_str(d, "m"), ip, cfg_str(d, "p"), cfg_str(d, "f"), found,
               ctx);
        n++;
    }
    // Units on the network the account doesn't list (or no account yet).
    for (mdns_result_t *r = results; r; r = r->next) {
        char type[DY_ROOT_LEN], serial[DY_SERIAL_LEN];
        if (!r->instance_name || !dy_instance_parse(r->instance_name, type, sizeof(type), serial, sizeof(serial))) {
            continue;
        }
        bool listed = false;
        cJSON_ArrayForEach(d, list)
        {
            listed = listed || !strcmp(cfg_str(d, "s"), serial);
        }
        if (listed) {
            continue;
        }
        char ip[KB_IP_LEN] = "";
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                snprintf(ip, sizeof(ip), IPSTR, IP2STR(&a->addr.u_addr.ip4));
                break;
            }
        }
        report(serial, type, NULL, NULL, ip, NULL, NULL, found, ctx);
        n++;
    }
    cJSON_Delete(doc);
    mdns_query_results_free(results);
    if (n) {
        ESP_LOGI(TAG, "%d unit(s) listed", n);
    }
    if (hidden) {
        ESP_LOGI(TAG, "%d device(s) of the Dyson account left out: not air treatment", hidden);
    }
    return ESP_OK;
}

static bool dyson_runs_reduced(const cJSON *cfg)
{
    return false;
}

static const kb_account_decl_t s_account = {
    .user_label = "email",
    .password_max = 64,
    .keeps_tls = false,
    .code_step = true,
    // The units need only what the device list brought, and a new list
    // takes a new code anyway.
    .token_only = true,
    .regions = DY_REGIONS,
};

static const kb_integration_t s_dyson = {
    .id = DY_INTEGRATION_ID,
    .brand = DY_BRAND,
    .unit_stack = 6144,
    .runs_reduced = dyson_runs_reduced,
    .min_gap_ms = 300,
    .poll_ms = POLL_MS,
    .account = &s_account,
    .discover = dyson_discover,
    .open = dyson_open,
    .poll = dyson_poll,
    .apply = dyson_apply,
    .close = dyson_close,
    .account_sign_in = dyson_sign_in,
    .account_start = dyson_start,
    .account_stop = dyson_stop,
};

const kb_integration_t *kb_int_dyson(void)
{
    return &s_dyson;
}
