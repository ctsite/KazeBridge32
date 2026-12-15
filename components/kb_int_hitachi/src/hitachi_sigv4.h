// SPDX-License-Identifier: GPL-3.0-or-later
//
// AWS Signature Version 4 in its query-string form (a presigned URL), as AWS
// IoT expects it for MQTT over WebSocket. Pure C with no ESP-IDF headers;
// the hashes come from hitachi_crypto.h.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HI_AMZ_DATE_LEN 17 // "20261215T093000Z" plus NUL

typedef struct {
    const char *access_key_id;
    const char *secret_key;
    const char *session_token;   // NULL or "" when the credentials have none
    const char *region;          // "ap-northeast-1"
    const char *service;         // "iotdevicegateway"
    const char *host;            // the value signed in the "host" header
    const char *path;            // canonical path, e.g. "/mqtt"
    const char *amz_date;        // "YYYYMMDDTHHMMSSZ"
    uint32_t expires_s;          // 0 leaves X-Amz-Expires out (AWS IoT)
    bool unsigned_payload;       // sign "UNSIGNED-PAYLOAD" instead of the empty body's hash (S3)
    bool token_after_signature;  // AWS IoT: the session token is appended unsigned
} hi_sigv4_t;

// Format Unix time as an X-Amz-Date value. Returns false for times before 1970.
bool hi_sigv4_amz_date(int64_t unix_s, char out[HI_AMZ_DATE_LEN]);

// RFC 3986 percent-encoding as SigV4 wants it: everything but A-Z a-z 0-9
// - _ . ~ becomes %XX (upper case). Returns the encoded length. Writes the
// result, NUL-terminated, only when `out` is not NULL and `out_len` is
// larger than that length; call with NULL first to size the buffer.
size_t hi_uri_encode(const char *in, char *out, size_t out_len);

// Lower-case hex of `n` bytes; `out` holds 2 * n + 1 characters.
void hi_hex(const uint8_t *in, size_t n, char *out);

// The steps, exposed for the tests. Each returns a malloc'd string, or NULL
// when memory ran out or a field is missing.
char *hi_sigv4_canonical_query(const hi_sigv4_t *p);
char *hi_sigv4_canonical_request(const hi_sigv4_t *p);
char *hi_sigv4_string_to_sign(const hi_sigv4_t *p, const char *canonical_request);
void hi_sigv4_signature(const hi_sigv4_t *p, const char *string_to_sign, char sig_hex[65]);

// The whole thing: "<path>?<canonical query>&X-Amz-Signature=<sig>", plus
// "&X-Amz-Security-Token=<token>" when the token goes after the signature.
// malloc'd; NULL on failure.
char *hi_sigv4_presign(const hi_sigv4_t *p);

#ifdef __cplusplus
}
#endif
