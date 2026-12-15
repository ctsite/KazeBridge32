// SPDX-License-Identifier: GPL-3.0-or-later
//
// TaiSEIA 101 as the Panasonic CZ-T006/T007 Wi-Fi module speaks it on the
// local network: a 6-byte PDU, hex encoded, posted in a UPnP SOAP call
// (SetSaanet) to /SmartHome/Control on TCP 57223.
//
//   request  [06, typeId, serviceId (| 0x80 for a write), dataHi, dataLo, xor]
//   reply    [length, typeId, serviceId, ..., xor]
//
// Reading register 0x08 (ALL_STATES) with type 0x00 returns every service
// the device has as (serviceId, hi, lo) triples. A service the device
// lacks is echoed back with service id 0x7F, and a refused command comes
// back as FFFFFFFFFFFF.

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "pn_proto.h"

uint8_t pn_xor(const uint8_t *data, size_t len)
{
    uint8_t c = 0;
    for (size_t i = 0; i < len; i++) {
        c ^= data[i];
    }
    return c;
}

void pn_pdu_make(uint8_t type, uint8_t service, uint16_t data, bool write, uint8_t out[PN_PDU_LEN])
{
    out[0] = 6;
    out[1] = type;
    out[2] = write ? (uint8_t)(0x80 | service) : (uint8_t)(service & 0x7F);
    out[3] = (uint8_t)(data >> 8);
    out[4] = (uint8_t)(data & 0xFF);
    out[5] = pn_xor(out, 5);
}

size_t pn_soap_body(const uint8_t *pdu, size_t pdu_len, char *out, size_t cap)
{
    char hex[2 * 16 + 1];
    if (pdu_len > 16) {
        return 0;
    }
    for (size_t i = 0; i < pdu_len; i++) {
        snprintf(hex + 2 * i, 3, "%02X", pdu[i]);
    }
    hex[2 * pdu_len] = '\0';
    int n = snprintf(out, cap,
                     "<?xml version=\"1.0\"?>"
                     "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                     "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
                     "<s:Body>"
                     "<u:SetSaanet xmlns:u=\"urn:schemas-upnp-org:service:SwitchPower:1\">"
                     "<NewSaanetValue>%s</NewSaanetValue>"
                     "</u:SetSaanet></s:Body></s:Envelope>",
                     hex);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

static const char *find(const char *hay, size_t len, const char *needle)
{
    size_t n = strlen(needle);
    for (size_t i = 0; i + n <= len; i++) {
        if (memcmp(hay + i, needle, n) == 0) {
            return hay + i;
        }
    }
    return NULL;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char)tolower((unsigned char)c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

pn_ret_t pn_ret_parse(const char *body, size_t len, uint8_t *raw, size_t cap, size_t *raw_len)
{
    static const char open[] = "<RetSaanetValue>";
    *raw_len = 0;
    const char *a = find(body, len, open);
    if (!a) {
        return PN_RET_MISSING;
    }
    a += sizeof(open) - 1;
    const char *b = find(a, len - (size_t)(a - body), "</RetSaanetValue>");
    if (!b || memchr(a, '<', (size_t)(b - a))) {
        return PN_RET_MISSING;
    }
    size_t n = (size_t)(b - a);
    if (n == 12 && strncasecmp(a, "FFFFFFFFFFFF", 12) == 0) {
        return PN_RET_REJECTED;
    }
    if (n % 2 || n / 2 > cap) {
        return PN_RET_INVALID;
    }
    for (size_t i = 0; i < n / 2; i++) {
        int hi = hexval(a[2 * i]), lo = hexval(a[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return PN_RET_INVALID;
        }
        raw[i] = (uint8_t)(hi << 4 | lo);
    }
    n /= 2;
    if (n < 6 || raw[0] != n || pn_xor(raw, n - 1) != raw[n - 1]) {
        return PN_RET_INVALID;
    }
    *raw_len = n;
    if ((raw[2] & 0x7F) == PN_SVC_UNSUPPORTED) {
        return PN_RET_UNSUPPORTED;
    }
    return PN_RET_OK;
}

int pn_all_states_parse(const uint8_t *raw, size_t len, pn_status_t *st)
{
    pn_status_clear(st);
    if (len < 4) {
        return 0;
    }
    const uint8_t *body = raw + 3;
    size_t n = len - 4; // without the header and the checksum
    int count = 0;
    for (size_t i = 0; i + 2 < n; i += 3) {
        if (body[i] < 128) {
            pn_status_set(st, body[i], (uint16_t)(body[i + 1] << 8 | body[i + 2]));
            count++;
        }
    }
    return count;
}
