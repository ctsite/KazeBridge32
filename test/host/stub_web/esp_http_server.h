// SPDX-License-Identifier: GPL-3.0-or-later
// Host stand-in for ESP-IDF's HTTP server: one cookie in, one header out.
#pragma once

#include <stddef.h>

#include "esp_err.h"

typedef void *httpd_handle_t;
typedef struct {
    const char *cookie; // what the browser sends as kb_session, or NULL
    const char *set;    // the last Set-Cookie
} httpd_req_t;

esp_err_t httpd_req_get_cookie_val(httpd_req_t *req, const char *name, char *val, size_t *len);
esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *field, const char *value);
