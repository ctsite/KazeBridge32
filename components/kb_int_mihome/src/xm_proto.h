// SPDX-License-Identifier: GPL-3.0-or-later
//
// Xiaomi Home without the network: the packets a device takes on the local
// network (miIO), the signed and encrypted requests of Xiaomi's cloud, the
// answers of its account service, and the device list read as it arrives.
// No ESP-IDF headers; host-tested in test/host/test_mihome.c. Spec:
// docs/mihome-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XM_INTEGRATION_ID "mihome"
#define XM_BRAND "Xiaomi Home"
#define XM_MAKER "Xiaomi"

// A unit's id, as the cloud gives it. With "mihome:" it has at most 32
// characters, all that Matter takes; those of air devices are far shorter.
#define XM_DID_LEN 26
#define XM_TOKEN_LEN 16

// ---- On the local network --------------------------------------------------------

#define XM_LAN_PORT 54321
#define XM_LAN_HEAD 32
#define XM_LAN_MAX 2048                  // the longest packet either way

// What every answer's head says: the device's own number and its clock,
// which the next request must carry.
typedef struct {
    uint32_t did_high;                   // 0 for most
    uint32_t did;
    uint32_t stamp;
} xm_lan_head_t;

// The packet that asks who is there. It needs no token.
void xm_lan_hello(uint8_t out[XM_LAN_HEAD]);
// The head of a packet; false when it isn't one.
bool xm_lan_head(const uint8_t *pkt, size_t len, xm_lan_head_t *out);
// A request (`json`, one object) as a packet of at most `cap` bytes. 0 when
// it doesn't fit.
size_t xm_lan_seal(const uint8_t token[XM_TOKEN_LEN], const xm_lan_head_t *head, const char *json, uint8_t *out,
                   size_t cap);
// The JSON of an answer, malloc'd and NUL-terminated, or NULL: no packet,
// or one sealed with another token.
char *xm_lan_open(const uint8_t token[XM_TOKEN_LEN], const uint8_t *pkt, size_t len);

// 32 hexadecimal digits.
bool xm_token_parse(const char *hex, uint8_t out[XM_TOKEN_LEN]);

// ---- The account -------------------------------------------------------------------

// The JSON after the account service's "&&&START&&&", or NULL.
cJSON *xm_account_json(const char *text);

// Where a person signs in, and where the bridge hears that they did.
typedef struct {
    char *page;                          // opened in the person's browser
    char *poll;                          // answers once they have signed in
    int valid_s;
} xm_link_t;
bool xm_link_parse(const char *text, xm_link_t *out);
void xm_link_free(xm_link_t *l);

// What the account service hands out. Every string is malloc'd or NULL.
typedef struct {
    char *user;                          // the account's number
    char *c_user;                        // the same, encrypted
    char *pass_token;                    // gets a new session without the person
    char *security;                      // base64, the key of the session's requests, which may come later
    char *location;                      // fetched once, its answer sets the service token
} xm_login_t;
// From the answer of `poll`, or of a renewal. False when it holds no
// session; `code` then says what the service answered (-1: nothing).
bool xm_login_parse(const char *text, xm_login_t *out, int *code);
void xm_login_free(xm_login_t *l);

// The session's key in an "Extension-Pragma" header, where the service puts
// it when its answer has none; malloc'd, or NULL.
char *xm_pragma_security(const char *value);
// Where a redirection from `base` leads, malloc'd, or NULL when that isn't
// https. `location` may be a whole address or a path.
char *xm_url_join(const char *base, const char *location);
// The address in `url`'s parameter skipUrl, malloc'd, or NULL. The service
// may end a sign-in on a page for the person to confirm, which leads on to
// that.
char *xm_url_skip(const char *url);

// The value of cookie `name` in a Set-Cookie header, malloc'd, or NULL.
char *xm_cookie(const char *set_cookie, const char *name);

// ---- Regions -----------------------------------------------------------------------

// The regions an account's devices may be registered in, as the page's list
// names them; "EU" is Europe as a whole.
#define XM_REGIONS "TW,CN,SG,EU,US,IN,RU"
// The server's own word for one ("de"), "" for mainland China's, or NULL.
const char *xm_region_server(const char *region);
// "https://sg.api.io.mi.com/app" into `out`.
bool xm_region_base(const char *region, char *out, size_t cap);

// ---- Requests to the cloud ----------------------------------------------------------

typedef struct {
    uint8_t s[256];
    uint8_t i, j;
} xm_rc4_t;
// The cipher as the cloud uses it: its first 1024 bytes are thrown away.
void xm_rc4_init(xm_rc4_t *c, const uint8_t *key, size_t len);
void xm_rc4_run(xm_rc4_t *c, const uint8_t *in, uint8_t *out, size_t len);

#define XM_KEY_LEN 32

// A request's form body for `path` ("/home/device_list") with `data`, its
// JSON; malloc'd. `random` and `minutes` (Unix time / 60) make the nonce.
// `key` opens the answer.
char *xm_cloud_body(const char *path, const char *data, const char *security, const uint8_t random[8],
                    uint32_t minutes, uint8_t key[XM_KEY_LEN]);

// An answer as it arrives: base64, decrypted, and the elements of its long
// arrays (`list`: their keys in the JSON, separated by commas) handed over
// one at a time, so a list of hundreds of devices never lies in memory
// whole. What remains, with the arrays empty, is parsed at the end.
typedef struct xm_rx xm_rx_t;
typedef void (*xm_item_cb)(const cJSON *item, void *ctx);
// `list` NULL: nothing is cut out. `rest_max`: the longest rest taken.
xm_rx_t *xm_rx_new(const uint8_t key[XM_KEY_LEN], const char *list, size_t rest_max, xm_item_cb cb, void *ctx);
void xm_rx_feed(xm_rx_t *rx, const char *text, size_t len);
// The rest, or NULL when the answer was no JSON or too long. Frees `rx`.
// `*skipped` counts elements too long to read.
cJSON *xm_rx_end(xm_rx_t *rx, int *skipped);

// What an answer says about the request as a whole.
typedef enum {
    XM_OK = 0,
    XM_SESSION_OVER,                     // the service token is no longer taken
    XM_REFUSED,
} xm_verdict_t;
xm_verdict_t xm_verdict(const cJSON *answer, char *why, size_t why_len);

// ---- The device list --------------------------------------------------------------

typedef struct {
    char did[XM_DID_LEN];
    char name[64];
    char model[32];
    char urn[96];                        // its type in the MIoT specification, "" when not given
    char ip[16];
    char mac[18];
    char token[2 * XM_TOKEN_LEN + 1];    // hexadecimal, "" when it has none
    char firmware[24];
    bool online;
} xm_device_t;

// One element of the list. False without an id.
bool xm_device_parse(const cJSON *item, xm_device_t *out);
// The same device from another list: what the first didn't say.
void xm_device_merge(xm_device_t *d, const xm_device_t *more);
// A number that names something, given as text or as a number, as text. ""
// when it is neither, or too long for a JSON number to hold exactly.
void xm_number_text(const cJSON *v, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
