// SPDX-License-Identifier: GPL-3.0-or-later
//
// HTTP(S) sessions to the adapters, on esp_http_client.

#include "daikin_http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls_errors.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_integration.h"
#include "kb_tls_local.h"

static const char *TAG = "http";

// What the official app sends; some adapters answer nothing else.
#define USER_AGENT "DaikinMobileController/1.0.0 CFNetwork/1410.0.3 Darwin/22.6.0"
#define FIRST_BUFFER 512
// How long a request waits for a TLS slot another unit holds.
#define TLS_SLOT_WAIT_MS 15000

struct dk_http {
    esp_http_client_handle_t client;
    char *host;
    char *uuid;
    uint16_t port;
    bool tls;
    bool quiet;
    bool tls_slot;
    bool used;              // the connection may be one kept from an earlier request
    uint32_t timeout_ms;
    uint32_t gap_ms;
    size_t max_reply;
    int64_t last_end_us;
    // The reply being collected.
    char *buf;
    size_t len;
    size_t cap;
    bool overflow;
    bool no_mem;
    bool te_chunked;        // the reply came with Transfer-Encoding: chunked
    int status;
};

static char *dup_str(const char *s)
{
    if (!s) {
        return NULL;
    }
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) {
        memcpy(d, s, n);
    }
    return d;
}

dk_http_t *dk_http_new(const dk_http_opts_t *o)
{
    dk_http_t *h = calloc(1, sizeof(*h));
    if (!h) {
        return NULL;
    }
    h->host = dup_str(o->host);
    h->uuid = dup_str(o->uuid);
    if (!h->host || (o->uuid && !h->uuid)) {
        free(h->host);
        free(h->uuid);
        free(h);
        return NULL;
    }
    h->port = o->port ? o->port : (o->tls ? 443 : 80);
    h->tls = o->tls;
    h->quiet = o->quiet;
    h->timeout_ms = o->timeout_ms;
    h->gap_ms = o->gap_ms;
    h->max_reply = o->max_reply;
    return h;
}

static void drop_client(dk_http_t *h)
{
    if (h->client) {
        esp_http_client_cleanup(h->client);
        h->client = NULL;
    }
    h->used = false;
}

void dk_http_free(dk_http_t *h)
{
    if (!h) {
        return;
    }
    drop_client(h);
    if (h->tls_slot) {
        kb_core_tls_release();
    }
    free(h->buf);
    free(h->host);
    free(h->uuid);
    free(h);
}

void dk_http_cap_timeout(dk_http_t *h, uint32_t timeout_ms)
{
    if (timeout_ms >= h->timeout_ms) {
        return;
    }
    h->timeout_ms = timeout_ms;
    if (h->client) {
        esp_http_client_set_timeout_ms(h->client, (int)timeout_ms);
    }
}

void dk_http_wait_gap(dk_http_t *h)
{
    if (!h->last_end_us || !h->gap_ms) {
        return;
    }
    int64_t wait_ms = (h->last_end_us + (int64_t)h->gap_ms * 1000 - esp_timer_get_time()) / 1000;
    if (wait_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)wait_ms) + 1);
    }
}

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    dk_http_t *h = evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value &&
        strcasecmp(evt->header_key, "Transfer-Encoding") == 0 && strcasecmp(evt->header_value, "chunked") == 0) {
        h->te_chunked = true;
        return ESP_OK;
    }
    if (evt->event_id != HTTP_EVENT_ON_DATA || evt->data_len <= 0 || h->overflow || h->no_mem) {
        return ESP_OK;
    }
    size_t n = (size_t)evt->data_len;
    if (h->len + n > h->max_reply) {
        // Drained and dropped: the request fails once the reply is read.
        h->overflow = true;
        return ESP_OK;
    }
    if (h->len + n + 1 > h->cap) {
        size_t cap;
        int64_t total = esp_http_client_get_content_length(evt->client);
        if (total > 0 && (uint64_t)total >= h->len + n && (uint64_t)total <= h->max_reply) {
            // The length is known: one buffer of that size. Doubling would
            // overshoot, and briefly hold the old buffer and the new one.
            cap = (size_t)total + 1;
        } else {
            cap = h->cap ? h->cap : FIRST_BUFFER;
            while (cap < h->len + n + 1) {
                cap *= 2;
            }
            if (cap > h->max_reply + 1) {
                cap = h->max_reply + 1;
            }
        }
        char *buf = realloc(h->buf, cap);
        if (!buf) {
            h->no_mem = true;
            return ESP_OK;
        }
        h->buf = buf;
        h->cap = cap;
    }
    memcpy(h->buf + h->len, evt->data, n);
    h->len += n;
    h->buf[h->len] = '\0';
    return ESP_OK;
}

static char *make_url(const dk_http_t *h, const char *path)
{
    bool v6 = strchr(h->host, ':') != NULL;
    size_t n = strlen(h->host) + strlen(path) + 32;
    char *url = malloc(n);
    if (url) {
        snprintf(url, n, "%s://%s%s%s:%u/%s", h->tls ? "https" : "http", v6 ? "[" : "", h->host, v6 ? "]" : "",
                 (unsigned)h->port, path[0] == '/' ? path + 1 : path);
    }
    return url;
}

static esp_err_t make_client(dk_http_t *h, const char *url)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = (int)h->timeout_ms,
        .disable_auto_redirect = true,
        .event_handler = on_event,
        .user_data = h,
        .buffer_size = 1024,
        .buffer_size_tx = 1024,
        .user_agent = USER_AGENT,
    };
    if (h->tls) {
        // The adapters present self-signed certificates, which aren't
        // checked, and their TLS is years old.
        cfg.transport_type = HTTP_TRANSPORT_OVER_SSL;
        cfg.skip_cert_common_name_check = true;
        cfg.tls_version = ESP_HTTP_CLIENT_TLS_VER_TLS_1_2;
        cfg.crt_bundle_attach = kb_tls_local_attach;
    }
    h->client = esp_http_client_init(&cfg);
    if (!h->client) {
        return ESP_ERR_NO_MEM;
    }
    if (h->uuid) {
        esp_http_client_set_header(h->client, "X-Daikin-uuid", h->uuid);
    }
    if (!h->tls) {
        // One connection per request: small adapter servers handle kept
        // connections badly, and a new TCP connection costs little.
        esp_http_client_set_header(h->client, "Connection", "close");
    }
    return ESP_OK;
}

static void log_path_of(const char *path, const char *log_path, char *out, size_t cap)
{
    if (log_path) {
        snprintf(out, cap, "%s", log_path);
        return;
    }
    const char *q = strchr(path, '?');
    size_t n = q ? (size_t)(q - path) : strlen(path);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, path, n);
    out[n] = '\0';
}

static esp_err_t perform_once(dk_http_t *h, const char *url, const char *json, int64_t *elapsed_us)
{
    esp_err_t err = ESP_OK;
    if (!h->client) {
        err = make_client(h, url);
        h->used = false;
    } else {
        err = esp_http_client_set_url(h->client, url);
    }
    if (err != ESP_OK) {
        return err;
    }
    if (json) {
        esp_http_client_set_method(h->client, HTTP_METHOD_POST);
        esp_http_client_set_header(h->client, "Content-Type", "application/json");
        esp_http_client_set_header(h->client, "Accept", "application/json; charset=UTF-8");
        esp_http_client_set_post_field(h->client, json, (int)strlen(json));
    } else {
        esp_http_client_set_method(h->client, HTTP_METHOD_GET);
        esp_http_client_set_post_field(h->client, NULL, 0);
        esp_http_client_delete_header(h->client, "Accept");
    }
    h->len = 0;
    h->overflow = false;
    h->no_mem = false;
    h->te_chunked = false;
    h->status = 0;
    if (h->buf) {
        h->buf[0] = '\0';
    }
    int64_t t0 = esp_timer_get_time();
    err = esp_http_client_perform(h->client);
    *elapsed_us = esp_timer_get_time() - t0;
    int status = esp_http_client_get_status_code(h->client);
    if ((err == ESP_ERR_HTTP_INCOMPLETE_DATA || err == ESP_ERR_HTTP_CONNECTION_CLOSED) && status > 0 &&
        !h->te_chunked && esp_http_client_get_content_length(h->client) < 0) {
        // A reply without a length ends when the adapter closes the
        // connection, which esp_http_client counts as incomplete: it is
        // all there.
        drop_client(h);
        err = ESP_OK;
    }
    if (err == ESP_OK) {
        h->status = status;
    }
    return err;
}

// mbedTLS's error when a request ended in a failed handshake, else 0.
static int handshake_error(dk_http_t *h, esp_err_t e)
{
    int code = 0;
    if (!h->tls || !h->client || e != ESP_ERR_HTTP_CONNECT ||
        esp_http_client_get_and_clear_last_tls_error(h->client, &code, NULL) != ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED) {
        return 0;
    }
    return code < 0 ? -code : code;
}

esp_err_t dk_http_request(dk_http_t *h, const char *path, const char *json, const char *log_path, dk_reply_t *reply,
                          char *err, size_t err_len)
{
    memset(reply, 0, sizeof(*reply));
    if (err && err_len) {
        err[0] = '\0';
    }
    char shown[64];
    log_path_of(path, log_path, shown, sizeof(shown));

    if (h->tls && !h->tls_slot) {
        if (!kb_core_tls_acquire(TLS_SLOT_WAIT_MS)) {
            snprintf(err, err_len, "No TLS slot free");
            ESP_LOGI(TAG, "%s: %s: no TLS slot free", h->host, shown);
            return ESP_ERR_INVALID_STATE;
        }
        h->tls_slot = true;
    }
    dk_http_wait_gap(h);

    char *url = make_url(h, path);
    if (!url) {
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    int64_t elapsed = 0;
    bool reused = h->client && h->used;
    esp_err_t e = perform_once(h, url, json, &elapsed);
    // A kept connection the adapter has closed meanwhile fails at once:
    // try again on a new one.
    if (e != ESP_OK && e != ESP_ERR_NO_MEM && reused && elapsed < (int64_t)h->timeout_ms * 1000 / 2) {
        drop_client(h);
        e = perform_once(h, url, json, &elapsed);
    }
    // A handshake now and then fails at once with nothing wrong at either
    // end; no request was sent yet, so it is safe to try once more. One the
    // two ends can't agree on would only fail again.
    int tls = handshake_error(h, e);
    if (tls && elapsed < (int64_t)h->timeout_ms * 1000 / 2 && kb_core_tls_error(tls, err, err_len) == ESP_FAIL) {
        ESP_LOGI(TAG, "%s: handshake failed (-0x%04x), trying again", h->host, (unsigned)tls);
        drop_client(h);
        e = perform_once(h, url, json, &elapsed);
        tls = handshake_error(h, e);
    }
    free(url);
    h->last_end_us = esp_timer_get_time();

    if (e == ESP_OK && h->no_mem) {
        e = ESP_ERR_NO_MEM;
    }
    if (e == ESP_OK && h->overflow) {
        snprintf(err, err_len, "Reply over %u KB", (unsigned)(h->max_reply / 1024));
        drop_client(h);
        if (!h->quiet) {
            ESP_LOGI(TAG, "%s: %s: reply over %u bytes", h->host, shown, (unsigned)h->max_reply);
        }
        return ESP_ERR_INVALID_SIZE;
    }
    if (e != ESP_OK) {
        esp_err_t ret;
        if (e == ESP_ERR_NO_MEM) {
            snprintf(err, err_len, "Out of memory");
            ret = ESP_ERR_NO_MEM;
        } else if (e == ESP_ERR_HTTP_EAGAIN || e == ESP_ERR_HTTP_READ_TIMEOUT ||
                   elapsed >= (int64_t)h->timeout_ms * 1000 - 200000) {
            snprintf(err, err_len, "Timeout after %u s", (unsigned)((h->timeout_ms + 500) / 1000));
            ret = ESP_ERR_TIMEOUT;
        } else if (tls) {
            ret = kb_core_tls_error(tls, err, err_len);
        } else if (e == ESP_ERR_HTTP_CONNECT) {
            snprintf(err, err_len, "Connection failed");
            ret = ESP_FAIL;
        } else {
            snprintf(err, err_len, "No answer (%s)", esp_err_to_name(e));
            ret = ESP_ERR_INVALID_RESPONSE;
        }
        drop_client(h);
        if (h->quiet) {
            ESP_LOGD(TAG, "%s: %s: %s", h->host, shown, err);
        } else {
            ESP_LOGI(TAG, "%s: %s: %s", h->host, shown, err);
        }
        return ret;
    }
    h->used = h->client && esp_http_client_is_persistent_connection(h->client);
    reply->status = h->status;
    if (!h->buf) {
        h->buf = malloc(1);
        if (!h->buf) {
            snprintf(err, err_len, "Out of memory");
            return ESP_ERR_NO_MEM;
        }
        h->cap = 1;
        h->buf[0] = '\0';
    }
    reply->body = h->buf;
    reply->len = h->len;
    if (reply->status != 200 && !h->quiet) {
        ESP_LOGI(TAG, "%s: %s: HTTP %d", h->host, shown, reply->status);
    }
    return ESP_OK;
}
