// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "kb_core.h"

#define WEB_MAX_JSON_BODY 4096
#define WEB_MAX_BACKUP (48 * 1024)

typedef struct {
    httpd_req_t *req;
    uint32_t client_ip;   // IPv4, network byte order; 0 when unknown
    bool hotspot;         // the client is on the setup hotspot
    bool session;         // a valid admin session
    bool setup;           // setup mode
    const char *path;     // after "/api/", without the query
    char cookie[112];     // Set-Cookie value, kept until the response is sent
} web_ctx_t;

extern httpd_handle_t g_web;

// Responses. web_json takes ownership of `body` (NULL sends "{}").
esp_err_t web_json(httpd_req_t *req, int status, cJSON *body);
// One part of a chunked JSON reply: `before`, then `body` printed and
// deleted, then `after`. The caller sets the type and ends the reply.
esp_err_t web_json_part(httpd_req_t *req, const char *before, cJSON *body, const char *after);
esp_err_t web_error(httpd_req_t *req, int status, const char *code);
esp_err_t web_text(httpd_req_t *req, const char *text);
const char *web_status_line(int status);

// Request bodies. NULL when missing, too large or malformed.
char *web_read_body(httpd_req_t *req, size_t max, size_t *len);
cJSON *web_read_json(httpd_req_t *req);

bool web_setup_mode(void);
// Whether a request counts as signed in: a session cookie, or without a
// password, a home-network request naming the bridge in its Host header.
// `*bad_host` is set when the Host header names something else.
bool web_signed_in(httpd_req_t *req, bool hotspot, bool *bad_host);
// Mark setup finished (needs the admin password): turns the setup
// endpoints off and the hotspot off after 5 minutes. `why` is logged.
esp_err_t web_finish_setup(const char *why);
uint32_t web_client_ip(httpd_req_t *req);

// Admin password and sessions (kb_web_auth.c).
typedef enum {
    WEB_ADMIN_UNSET,    // no password and no choice yet
    WEB_ADMIN_SET,
    WEB_ADMIN_DECLINED, // the person chose to go without one
} web_admin_t;
web_admin_t auth_admin(void);
const char *auth_admin_name(web_admin_t a);
bool auth_admin_set(void);
void auth_admin_forget(void); // the "admin" document changed behind auth's back
esp_err_t auth_decline(void);  // go without a password, removing any
bool auth_check_password(const char *password);
esp_err_t auth_set_password(const char *password);
bool auth_session_valid(httpd_req_t *req);
// Signs the client in: until its session ends, or with `stay` until it is
// signed out (docs/http-api.md#admin). Fills ctx->cookie. False when it was
// to stay and that couldn't be stored; it then has an ordinary session.
bool auth_new_session(web_ctx_t *ctx, bool stay);
void auth_renew_cookie(web_ctx_t *ctx); // for a client that stays signed in
int auth_stay_count(void);
void auth_end_session(web_ctx_t *ctx);  // fills ctx->cookie with an expired one
esp_err_t auth_end_all(void); // everybody, those who stay signed in too
int auth_locked_s(uint32_t ip);
void auth_failed(uint32_t ip);
void auth_succeeded(uint32_t ip);

// JSON shapes (kb_web_json.c).
cJSON *json_unit_summary(const kb_unit_info_t *u);
cJSON *json_unit_detail(const kb_unit_info_t *u);
cJSON *json_bridge_status(void);
cJSON *json_bridge_info(void);
cJSON *json_info(const web_ctx_t *ctx);
cJSON *json_account(const kb_integration_t *in, bool with_user);
char *text_bridge_debug(void);
char *text_unit_debug(const kb_unit_info_t *u);
int json_controllers(void);

// The API (kb_web_api.c).
esp_err_t api_dispatch(web_ctx_t *ctx);
esp_err_t api_logs(httpd_req_t *req);

// WebSocket (kb_web_ws.c).
void ws_init(void);
esp_err_t ws_admit(httpd_req_t *req);
esp_err_t ws_welcome(httpd_req_t *req);
esp_err_t ws_handler(httpd_req_t *req);
void ws_close_fd(int fd);
void ws_close_all(void);

// QR code for the pairing payload (kb_web_qr.c).
cJSON *qr_json(const char *text);
