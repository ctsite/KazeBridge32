// SPDX-License-Identifier: GPL-3.0-or-later
//
// Replies of the Panasonic Wi-Fi module on the local network: SSDP answers,
// /device.xml, and HTTP responses. The module's embedded server ends lines
// with a bare LF, which strict parsers (esp_http_client's among them)
// reject, so responses are parsed here leniently.

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "pn_proto.h"

static bool contains_ci(const char *hay, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= len; i++) {
        if (strncasecmp(hay + i, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

bool pn_ssdp_is_module(const char *reply, size_t len)
{
    static const char *const MARKERS[] = {"switchpower", "57223", "airconditon", "panasonic"};
    for (size_t i = 0; i < sizeof(MARKERS) / sizeof(MARKERS[0]); i++) {
        if (contains_ci(reply, len, MARKERS[i])) {
            return true;
        }
    }
    return false;
}

// The text of the first <tag>...</tag>, trimmed; false when absent.
static bool xml_tag(const char *xml, size_t len, const char *tag, char *out, size_t cap)
{
    char open[40], close[40];
    size_t tl = strlen(tag);
    if (tl + 4 > sizeof(open)) {
        return false;
    }
    open[0] = '<';
    memcpy(open + 1, tag, tl);
    open[tl + 1] = '>';
    open[tl + 2] = '\0';
    close[0] = '<';
    close[1] = '/';
    memcpy(close + 2, tag, tl);
    close[tl + 2] = '>';
    close[tl + 3] = '\0';
    size_t ol = tl + 2, cl = tl + 3;
    for (size_t i = 0; i + ol <= len; i++) {
        if (strncasecmp(xml + i, open, ol) != 0) {
            continue;
        }
        size_t a = i + ol, b = a;
        while (b < len && xml[b] != '<') {
            b++;
        }
        if (b + cl > len || strncasecmp(xml + b, close, cl) != 0) {
            return false;
        }
        while (a < b && isspace((unsigned char)xml[a])) {
            a++;
        }
        while (b > a && isspace((unsigned char)xml[b - 1])) {
            b--;
        }
        size_t n = b - a < cap - 1 ? b - a : cap - 1;
        memcpy(out, xml + a, n);
        out[n] = '\0';
        return true;
    }
    return false;
}

bool pn_device_xml_parse(const char *xml, size_t len, pn_module_info_t *out)
{
    char buf[96];
    memset(out, 0, sizeof(*out));
    // UDN looks like "uuid:<hex>-...-00000000AB01"; the last part is the MAC.
    if (xml_tag(xml, len, "UDN", buf, sizeof(buf))) {
        const char *tail = strrchr(buf, '-');
        tail = tail ? tail + 1 : buf;
        bool ok = strlen(tail) == 12;
        for (int i = 0; ok && i < 12; i++) {
            ok = isxdigit((unsigned char)tail[i]);
        }
        if (ok) {
            for (int i = 0; i < 12; i++) {
                out->mac[i] = (char)tolower((unsigned char)tail[i]);
            }
            out->mac[12] = '\0';
        }
    }
    xml_tag(xml, len, "modelName", out->model, sizeof(out->model));
    // modelDescription looks like "WiFi with SAANET Module:SW_VER 2.1.2 ...".
    if (xml_tag(xml, len, "modelDescription", buf, sizeof(buf))) {
        for (char *p = buf; *p; p++) {
            if (strncasecmp(p, "SW_VER", 6) != 0) {
                continue;
            }
            char *q = p + 6;
            if (!isspace((unsigned char)*q)) {
                continue;
            }
            while (isspace((unsigned char)*q)) {
                q++;
            }
            size_t n = 0;
            while ((isdigit((unsigned char)q[n]) || q[n] == '.') && n < sizeof(out->firmware) - 1) {
                n++;
            }
            memcpy(out->firmware, q, n);
            out->firmware[n] = '\0';
            break;
        }
    }
    return out->mac[0] != '\0';
}

// ---- HTTP ---------------------------------------------------------------------

// The end of the header block: after "\n\n" or "\n\r\n"; 0 when not there yet.
static size_t header_end(const char *buf, size_t len)
{
    for (size_t i = 0; i + 1 < len; i++) {
        if (buf[i] != '\n') {
            continue;
        }
        if (buf[i + 1] == '\n') {
            return i + 2;
        }
        if (buf[i + 1] == '\r' && i + 2 < len && buf[i + 2] == '\n') {
            return i + 3;
        }
    }
    return 0;
}

// Walk a chunked body. With `out` set, the data is moved to its start.
// Returns 1 complete, 0 incomplete, -1 malformed; *total gets the data length.
static int dechunk(char *body, size_t len, bool compact, size_t *total)
{
    size_t pos = 0, w = 0;
    *total = 0;
    for (;;) {
        size_t line = pos;
        while (line < len && body[line] != '\n') {
            line++;
        }
        if (line >= len) {
            return 0;
        }
        char *end = NULL;
        unsigned long size = strtoul(body + pos, &end, 16);
        if (end == body + pos) {
            return -1;
        }
        pos = line + 1;
        if (size == 0) {
            *total = w;
            return 1;
        }
        if (size > len || pos + size > len) {
            return 0;
        }
        if (compact) {
            memmove(body + w, body + pos, size);
        }
        w += size;
        pos += size;
        // The data's own line end, CRLF or a bare LF.
        if (pos < len && body[pos] == '\r') {
            pos++;
        }
        if (pos >= len) {
            return 0;
        }
        if (body[pos] != '\n') {
            return -1;
        }
        pos++;
    }
}

int pn_http_parse(char *buf, size_t len, bool eof, pn_http_resp_t *out)
{
    memset(out, 0, sizeof(*out));
    size_t hend = header_end(buf, len);
    if (!hend) {
        return eof ? -1 : 0;
    }
    if (len < 12 || strncmp(buf, "HTTP/", 5) != 0) {
        return -1;
    }
    const char *sp = memchr(buf, ' ', hend);
    if (!sp || sp + 4 > buf + hend || !isdigit((unsigned char)sp[1]) || !isdigit((unsigned char)sp[2]) ||
        !isdigit((unsigned char)sp[3])) {
        return -1;
    }
    out->status = (sp[1] - '0') * 100 + (sp[2] - '0') * 10 + (sp[3] - '0');

    long content_length = -1;
    bool chunked = false;
    size_t pos = 0;
    while (pos < hend) {
        size_t e = pos;
        while (e < hend && buf[e] != '\n') {
            e++;
        }
        const char *line = buf + pos;
        size_t ll = e - pos;
        if (ll >= 15 && strncasecmp(line, "Content-Length:", 15) == 0) {
            content_length = strtol(line + 15, NULL, 10);
        } else if (ll >= 18 && strncasecmp(line, "Transfer-Encoding:", 18) == 0 &&
                   contains_ci(line + 18, ll - 18, "chunked")) {
            chunked = true;
        }
        pos = e + 1;
    }

    char *body = buf + hend;
    size_t avail = len - hend;
    if (chunked) {
        size_t total;
        int r = dechunk(body, avail, false, &total);
        if (r == 0 && !eof) {
            return 0;
        }
        if (r != 1) {
            return -1;
        }
        dechunk(body, avail, true, &total);
        out->body = body;
        out->body_len = total;
        return 1;
    }
    if (content_length >= 0) {
        if (avail >= (size_t)content_length) {
            out->body = body;
            out->body_len = (size_t)content_length;
            return 1;
        }
        if (!eof) {
            return 0;
        }
        // Lenient: a short body on a closed connection is what we got.
    } else if (!eof) {
        return 0;
    }
    out->body = body;
    out->body_len = avail;
    return 1;
}
