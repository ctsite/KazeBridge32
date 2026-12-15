// SPDX-License-Identifier: GPL-3.0-or-later
//
// AWS Signature Version 4, query-string form. See hitachi_sigv4.h.

#include "hitachi_sigv4.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "hitachi_crypto.h"

#define ALGORITHM "AWS4-HMAC-SHA256"
// SHA-256 of the empty body, which is what a WebSocket upgrade carries.
#define EMPTY_SHA256 "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

bool hi_sigv4_amz_date(int64_t unix_s, char out[HI_AMZ_DATE_LEN])
{
    if (unix_s < 0) {
        out[0] = '\0';
        return false;
    }
    time_t t = (time_t)unix_s;
    struct tm tm;
    if (!gmtime_r(&t, &tm)) {
        out[0] = '\0';
        return false;
    }
    return strftime(out, HI_AMZ_DATE_LEN, "%Y%m%dT%H%M%SZ", &tm) == HI_AMZ_DATE_LEN - 1;
}

static bool unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
           c == '_' || c == '.' || c == '~';
}

size_t hi_uri_encode(const char *in, char *out, size_t out_len)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        n += unreserved(*p) ? 1 : 3;
    }
    if (!out || out_len <= n) {
        return n;
    }
    char *o = out;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        if (unreserved(*p)) {
            *o++ = (char)*p;
        } else {
            *o++ = '%';
            *o++ = hex[*p >> 4];
            *o++ = hex[*p & 15];
        }
    }
    *o = '\0';
    return n;
}

void hi_hex(const uint8_t *in, size_t n, char *out)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hex[in[i] >> 4];
        out[2 * i + 1] = hex[in[i] & 15];
    }
    out[2 * n] = '\0';
}

// malloc'd printf.
static char *str_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *str_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return NULL;
    }
    char *s = malloc((size_t)n + 1);
    if (!s) {
        return NULL;
    }
    va_start(ap, fmt);
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return s;
}

static char *uri_encode_dup(const char *in)
{
    size_t n = hi_uri_encode(in, NULL, 0);
    char *s = malloc(n + 1);
    if (s) {
        hi_uri_encode(in, s, n + 1);
    }
    return s;
}

static bool has_token(const hi_sigv4_t *p)
{
    return p->session_token && p->session_token[0];
}

static bool valid(const hi_sigv4_t *p)
{
    return p->access_key_id && p->secret_key && p->region && p->service && p->host && p->path &&
           p->amz_date && strlen(p->amz_date) == HI_AMZ_DATE_LEN - 1;
}

char *hi_sigv4_canonical_query(const hi_sigv4_t *p)
{
    if (!valid(p)) {
        return NULL;
    }
    // The credential is "<key id>/<yyyymmdd>/<region>/<service>/aws4_request",
    // encoded as one value.
    char *cred_raw = str_printf("%s/%.8s/%s/%s/aws4_request", p->access_key_id, p->amz_date, p->region,
                                p->service);
    char *cred = cred_raw ? uri_encode_dup(cred_raw) : NULL;
    free(cred_raw);
    char *token = NULL;
    if (has_token(p) && !p->token_after_signature) {
        token = uri_encode_dup(p->session_token);
        if (!token) {
            free(cred);
            return NULL;
        }
    }
    char expires[32] = "";
    if (p->expires_s) {
        snprintf(expires, sizeof(expires), "&X-Amz-Expires=%u", (unsigned)p->expires_s);
    }
    char *q = NULL;
    if (cred) {
        // Parameters in byte order of their names, as SigV4 requires.
        q = str_printf("X-Amz-Algorithm=" ALGORITHM "&X-Amz-Credential=%s&X-Amz-Date=%s%s%s%s"
                       "&X-Amz-SignedHeaders=host",
                       cred, p->amz_date, expires, token ? "&X-Amz-Security-Token=" : "", token ? token : "");
    }
    free(cred);
    free(token);
    return q;
}

char *hi_sigv4_canonical_request(const hi_sigv4_t *p)
{
    char *query = hi_sigv4_canonical_query(p);
    if (!query) {
        return NULL;
    }
    // The canonical host header value is lower case.
    size_t hl = strlen(p->host);
    char *host = malloc(hl + 1);
    if (!host) {
        free(query);
        return NULL;
    }
    for (size_t i = 0; i <= hl; i++) {
        char c = p->host[i];
        host[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    char *req = str_printf("GET\n%s\n%s\nhost:%s\n\nhost\n%s", p->path, query, host,
                           p->unsigned_payload ? "UNSIGNED-PAYLOAD" : EMPTY_SHA256);
    free(host);
    free(query);
    return req;
}

char *hi_sigv4_string_to_sign(const hi_sigv4_t *p, const char *canonical_request)
{
    if (!valid(p) || !canonical_request) {
        return NULL;
    }
    uint8_t digest[HI_SHA256_LEN];
    char hex[2 * HI_SHA256_LEN + 1];
    hi_sha256(canonical_request, strlen(canonical_request), digest);
    hi_hex(digest, sizeof(digest), hex);
    return str_printf(ALGORITHM "\n%s\n%.8s/%s/%s/aws4_request\n%s", p->amz_date, p->amz_date, p->region,
                      p->service, hex);
}

void hi_sigv4_signature(const hi_sigv4_t *p, const char *string_to_sign, char sig_hex[65])
{
    // kSigning = HMAC(HMAC(HMAC(HMAC("AWS4" + secret, date), region), service), "aws4_request")
    // Key and output never share a buffer.
    uint8_t a[HI_SHA256_LEN], b[HI_SHA256_LEN];
    size_t sl = strlen(p->secret_key);
    uint8_t *seed = malloc(sl + 4);
    if (!seed) {
        sig_hex[0] = '\0';
        return;
    }
    memcpy(seed, "AWS4", 4);
    memcpy(seed + 4, p->secret_key, sl);
    hi_hmac_sha256(seed, sl + 4, p->amz_date, 8, a);
    memset(seed, 0, sl + 4);
    free(seed);
    hi_hmac_sha256(a, sizeof(a), p->region, strlen(p->region), b);
    hi_hmac_sha256(b, sizeof(b), p->service, strlen(p->service), a);
    hi_hmac_sha256(a, sizeof(a), "aws4_request", 12, b);
    hi_hmac_sha256(b, sizeof(b), string_to_sign, strlen(string_to_sign), a);
    hi_hex(a, sizeof(a), sig_hex);
    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));
}

char *hi_sigv4_presign(const hi_sigv4_t *p)
{
    char *req = hi_sigv4_canonical_request(p);
    char *sts = req ? hi_sigv4_string_to_sign(p, req) : NULL;
    free(req);
    if (!sts) {
        return NULL;
    }
    char sig[65];
    hi_sigv4_signature(p, sts, sig);
    free(sts);
    if (!sig[0]) {
        return NULL;
    }
    char *query = hi_sigv4_canonical_query(p);
    char *token = NULL;
    if (query && has_token(p) && p->token_after_signature) {
        token = uri_encode_dup(p->session_token);
        if (!token) {
            free(query);
            return NULL;
        }
    }
    char *url = NULL;
    if (query) {
        url = str_printf("%s?%s&X-Amz-Signature=%s%s%s", p->path, query, sig, token ? "&X-Amz-Security-Token=" : "",
                         token ? token : "");
    }
    free(query);
    free(token);
    return url;
}
