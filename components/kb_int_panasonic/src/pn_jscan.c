// SPDX-License-Identifier: GPL-3.0-or-later
//
// A streaming JSON splitter for large replies (the Smart App device list
// with every model's command list). It is fed the body in chunks as they
// arrive, keeps only the path to the current position, and hands over
// small objects whole (one device, one command) for cJSON to parse. So the
// full reply is never held in RAM.

#include <string.h>

#include "pn_proto.h"

enum { M_VALUE = 0, M_STRING, M_SCALAR, M_CAPTURE };

void pn_jscan_init(pn_jscan_t *s, const pn_js_cb_t *cb, void *ctx, char *buf, size_t buf_size)
{
    memset(s, 0, sizeof(*s));
    s->cb = *cb;
    s->ctx = ctx;
    s->cap = buf;
    s->cap_size = buf_size;
}

static pn_js_frame_t *top(pn_jscan_t *s)
{
    return s->depth > 0 ? &s->f[s->depth - 1] : NULL;
}

static void start_capture(pn_jscan_t *s, char c, bool discard)
{
    s->mode = M_CAPTURE;
    s->nest = 1;
    s->cap_str = false;
    s->cap_esc = false;
    s->cap_over = false;
    s->cap_discard = discard;
    s->cap_len = 0;
    if (!discard && s->cap_size > 1) {
        s->cap[s->cap_len++] = c;
    }
}

static void end_token(pn_jscan_t *s, bool is_string)
{
    s->tok[s->tok_len < sizeof(s->tok) ? s->tok_len : sizeof(s->tok) - 1] = '\0';
    pn_js_frame_t *t = top(s);
    if (is_string && s->is_key && t) {
        size_t n = s->tok_len < PN_JS_KEY - 1 ? s->tok_len : PN_JS_KEY - 1;
        memcpy(t->key, s->tok, n);
        t->key[n] = '\0';
        t->expect_key = false;
    } else if (s->cb.scalar) {
        s->cb.scalar(s->ctx, s->f, s->depth, s->tok, s->tok_len, is_string);
    }
    s->tok_len = 0;
}

static void value_char(pn_jscan_t *s, char c)
{
    pn_js_frame_t *t = top(s);
    switch (c) {
    case ' ':
    case '\t':
    case '\r':
    case '\n':
    case ':':
        return;
    case '{':
    case '[':
        if (c == '{' && s->depth > 0 && s->cb.want && s->cb.want(s->ctx, s->f, s->depth)) {
            start_capture(s, c, false);
            return;
        }
        if (s->depth >= PN_JS_DEPTH) {
            start_capture(s, c, true); // too deep to track: skip it
            return;
        }
        s->f[s->depth].is_array = c == '[';
        s->f[s->depth].expect_key = c == '{';
        s->f[s->depth].index = 0;
        s->f[s->depth].key[0] = '\0';
        s->depth++;
        return;
    case '}':
    case ']':
        if (s->depth == 0) {
            s->error = true;
            return;
        }
        if (s->cb.end) {
            s->cb.end(s->ctx, s->f, s->depth);
        }
        s->depth--;
        return;
    case ',':
        if (t) {
            if (t->is_array) {
                t->index++;
            } else {
                t->expect_key = true;
            }
        }
        return;
    case '"':
        s->mode = M_STRING;
        s->esc = false;
        s->tok_len = 0;
        s->is_key = t && !t->is_array && t->expect_key;
        return;
    default:
        s->mode = M_SCALAR;
        s->tok_len = 0;
        s->tok[s->tok_len++] = c;
        return;
    }
}

static void capture_char(pn_jscan_t *s, char c)
{
    if (!s->cap_discard) {
        if (s->cap_len + 1 < s->cap_size) {
            s->cap[s->cap_len++] = c;
        } else {
            s->cap_over = true;
        }
    }
    if (s->cap_str) {
        if (s->cap_esc) {
            s->cap_esc = false;
        } else if (c == '\\') {
            s->cap_esc = true;
        } else if (c == '"') {
            s->cap_str = false;
        }
        return;
    }
    if (c == '"') {
        s->cap_str = true;
    } else if (c == '{' || c == '[') {
        s->nest++;
    } else if (c == '}' || c == ']') {
        if (--s->nest == 0) {
            s->mode = M_VALUE;
            if (!s->cap_discard && s->cb.object) {
                if (s->cap_over) {
                    s->cb.object(s->ctx, s->f, s->depth, NULL, 0);
                } else {
                    s->cap[s->cap_len] = '\0';
                    s->cb.object(s->ctx, s->f, s->depth, s->cap, s->cap_len);
                }
            }
        }
    }
}

void pn_jscan_feed(pn_jscan_t *s, const char *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char c = data[i];
        switch (s->mode) {
        case M_STRING:
            if (s->esc) {
                s->esc = false;
            } else if (c == '\\') {
                s->esc = true;
            } else if (c == '"') {
                s->mode = M_VALUE;
                end_token(s, true);
                continue;
            }
            if (s->tok_len < sizeof(s->tok) - 1) {
                s->tok[s->tok_len++] = c;
            } else {
                s->tok_len = sizeof(s->tok) - 1; // keep consuming, drop the rest
            }
            break;
        case M_SCALAR:
            if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                s->mode = M_VALUE;
                end_token(s, false);
                value_char(s, c);
            } else if (s->tok_len < sizeof(s->tok) - 1) {
                s->tok[s->tok_len++] = c;
            }
            break;
        case M_CAPTURE:
            capture_char(s, c);
            break;
        default:
            value_char(s, c);
            break;
        }
    }
}
