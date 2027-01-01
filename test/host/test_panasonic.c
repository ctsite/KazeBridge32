// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for kb_int_panasonic's protocol code: cloud JSON, command list
// resolution, TaiSEIA PDUs, status translation per kind, and the module's
// local replies.

#include <stdlib.h>

#include "check.h"
#include "pn_proto.h"
#include "pn_vocab_extra.h"

// ---- Helpers ----------------------------------------------------------------

static pn_devlist_t *load_devlist(const char *path, size_t chunk)
{
    size_t len;
    char *buf = check_read_file(path, &len);
    if (!buf) {
        return NULL;
    }
    pn_devlist_t *d = pn_devlist_new();
    for (size_t i = 0; i < len; i += chunk) {
        pn_devlist_feed(d, buf + i, len - i < chunk ? len - i : chunk);
    }
    free(buf);
    return d;
}

static const pn_device_t *find_dev(const pn_devlist_t *d, const char *gwid)
{
    for (int i = 0; i < pn_devlist_count(d); i++) {
        if (strcmp(pn_devlist_get(d, i)->gwid, gwid) == 0) {
            return pn_devlist_get(d, i);
        }
    }
    return NULL;
}

static void profile_of(const char *path, const char *gwid, pn_profile_t *p, bool *from_list)
{
    pn_devlist_t *d = load_devlist(path, 1 << 20);
    const pn_device_t *dev = d ? find_dev(d, gwid) : NULL;
    CHECK(dev != NULL);
    if (dev) {
        bool r = pn_devlist_profile(d, dev, p);
        if (from_list) {
            *from_list = r;
        }
    }
    pn_devlist_free(d);
}

// ---- Strings and identifiers --------------------------------------------------

static void test_strings(void)
{
    char buf[8];
    pn_copy_utf8(buf, "abc", sizeof(buf));
    CHECK_STR(buf, "abc");
    // The three-character name is 9 bytes: only two characters (6 bytes) fit in 7 + NUL.
    pn_copy_utf8(buf, "除濕機", sizeof(buf));
    CHECK_STR(buf, "除濕");
    pn_copy_utf8(buf, "ab除濕機", sizeof(buf));
    CHECK_STR(buf, "ab除"); // 2 + 3 + 3 bytes would need 9
    pn_copy_utf8(buf, "abcde除", sizeof(buf));
    CHECK_STR(buf, "abcde");

    char mac[13], col[18];
    CHECK(pn_gwid_mac("00000000AB01", mac));
    CHECK_STR(mac, "00000000ab01");
    CHECK(pn_gwid_mac("00-00-00-00-ab-03", mac));
    CHECK_STR(mac, "00000000ab03");
    CHECK(pn_gwid_mac("00:00:00:00:AB:03", mac));
    CHECK(!pn_gwid_mac("Ab0+Cd1/Ef2=", mac));
    CHECK_STR(mac, "");
    CHECK(!pn_gwid_mac("00000000AB0", mac));
    CHECK(!pn_gwid_mac("00000000AB011", mac));
    pn_mac_colons("00000000ab01", col);
    CHECK_STR(col, "00:00:00:00:ab:01");

    // Unit IDs never change: these are in people's settings.
    char id[PN_LOCAL_ID_LEN];
    pn_local_id("00-00-00-00-AB-03", id);
    CHECK_STR(id, "00000000ab03");
    pn_local_id("Ab0+Cd1/Ef2=", id);
    CHECK_STR(id, "gw175605fa1627c5fe");
    pn_local_id("aB0+Cd1/Ef2=", id); // another device: the case counts
    CHECK_STR(id, "gw60b091d477ebf1be");

    CHECK_INT(pn_kind_for_type(1), KB_KIND_CLIMATE);
    CHECK_INT(pn_kind_for_type(4), KB_KIND_DEHUMIDIFIER);
    CHECK_INT(pn_kind_for_type(8), KB_KIND_AIR_PURIFIER);
    CHECK_INT(pn_kind_for_type(14), KB_KIND_VENTILATOR);
    CHECK_INT(pn_kind_for_type(15), KB_KIND_FAN);
    // Washers, dryers, fridges and smart switches stay unsupported.
    CHECK_INT(pn_kind_for_type(2), KB_KIND_UNKNOWN);
    CHECK_INT(pn_kind_for_type(3), KB_KIND_UNKNOWN);
    CHECK_INT(pn_kind_for_type(6), KB_KIND_UNKNOWN);
    CHECK_INT(pn_kind_for_type(17), KB_KIND_UNKNOWN);
}

// ---- TaiSEIA ---------------------------------------------------------------------

static void test_pdu(void)
{
    uint8_t pdu[PN_PDU_LEN];
    pn_pdu_make(0x00, PN_SVC_ALL_STATES, 0xFFFF, false, pdu);
    const uint8_t all[] = {0x06, 0x00, 0x08, 0xFF, 0xFF, 0x0E};
    CHECK(memcmp(pdu, all, 6) == 0);

    pn_pdu_make(0x04, 0x00, 1, true, pdu);
    const uint8_t on[] = {0x06, 0x04, 0x80, 0x00, 0x01, 0x83};
    CHECK(memcmp(pdu, on, 6) == 0);
    CHECK_INT(pn_xor(pdu, 5), pdu[5]);

    pn_pdu_make(0x01, 0x03, 0x1A, true, pdu);
    CHECK_INT(pdu[2], 0x83);
    CHECK_INT(pdu[4], 0x1A);

    char body[512];
    pn_pdu_make(0x00, PN_SVC_ALL_STATES, 0xFFFF, false, pdu);
    size_t n = pn_soap_body(pdu, 6, body, sizeof(body));
    CHECK(n > 0 && n == strlen(body));
    CHECK(strstr(body, "<NewSaanetValue>060008FFFF0E</NewSaanetValue>") != NULL);
    CHECK(strstr(body, "urn:schemas-upnp-org:service:SwitchPower:1") != NULL);
    CHECK_INT(pn_soap_body(pdu, 6, body, 40), 0);
}

static void test_ret(void)
{
    uint8_t raw[64];
    size_t rl;
    // A write echoed back: [06, 04, 80, 00, 01, xor].
    const char *ok = "<s:Body><u:SetSaanetResponse><RetSaanetValue>060480000183</RetSaanetValue></u:SetSaanetResponse>";
    CHECK_INT(pn_ret_parse(ok, strlen(ok), raw, sizeof(raw), &rl), PN_RET_OK);
    CHECK_INT(rl, 6);
    CHECK_INT(raw[2], 0x80);

    const char *rej = "<RetSaanetValue>ffffffffffff</RetSaanetValue>";
    CHECK_INT(pn_ret_parse(rej, strlen(rej), raw, sizeof(raw), &rl), PN_RET_REJECTED);

    const char *badxor = "<RetSaanetValue>060480000184</RetSaanetValue>";
    CHECK_INT(pn_ret_parse(badxor, strlen(badxor), raw, sizeof(raw), &rl), PN_RET_INVALID);

    const char *badlen = "<RetSaanetValue>070480000183</RetSaanetValue>";
    CHECK_INT(pn_ret_parse(badlen, strlen(badlen), raw, sizeof(raw), &rl), PN_RET_INVALID);

    const char *odd = "<RetSaanetValue>06048000018</RetSaanetValue>";
    CHECK_INT(pn_ret_parse(odd, strlen(odd), raw, sizeof(raw), &rl), PN_RET_INVALID);

    const char *nothex = "<RetSaanetValue>0604800001zz</RetSaanetValue>";
    CHECK_INT(pn_ret_parse(nothex, strlen(nothex), raw, sizeof(raw), &rl), PN_RET_INVALID);

    // Unavailable service: id 0xFF (0x7F with the write bit).
    uint8_t u[6] = {0x06, 0x04, 0xFF, 0xFF, 0xFF, 0};
    u[5] = pn_xor(u, 5);
    char un[80];
    snprintf(un, sizeof(un), "<RetSaanetValue>%02X%02X%02X%02X%02X%02X</RetSaanetValue>", u[0], u[1], u[2], u[3],
             u[4], u[5]);
    CHECK_INT(pn_ret_parse(un, strlen(un), raw, sizeof(raw), &rl), PN_RET_UNSUPPORTED);

    const char *missing = "<s:Fault>nope</s:Fault>";
    CHECK_INT(pn_ret_parse(missing, strlen(missing), raw, sizeof(raw), &rl), PN_RET_MISSING);
    const char *open = "<RetSaanetValue>0604";
    CHECK_INT(pn_ret_parse(open, strlen(open), raw, sizeof(raw), &rl), PN_RET_MISSING);
    // Truncated in the middle of the tag: never read past the length.
    CHECK_INT(pn_ret_parse(ok, 20, raw, sizeof(raw), &rl), PN_RET_MISSING);

    // ALL_STATES: [len, type, 0x08, (svc, hi, lo)..., xor]
    uint8_t all[3 + 3 * 4 + 1] = {sizeof(all), 0x04, 0x08, 0x00, 0x00, 0x01, 0x07, 0x00, 0x3E,
                                  0x04, 0x00, 0x03, 0x21, 0xFF, 0xFD, 0};
    all[sizeof(all) - 1] = pn_xor(all, sizeof(all) - 1);
    pn_status_t st;
    CHECK_INT(pn_all_states_parse(all, sizeof(all), &st), 4);
    CHECK_INT(pn_status_count(&st), 4);
    CHECK(pn_status_has(&st, 0x00));
    CHECK_INT(pn_status_get(&st, 0x00), 1);
    CHECK_INT(pn_status_get(&st, 0x07), 62);
    CHECK_INT(pn_status_get(&st, 0x04), 3);
    CHECK_INT((int16_t)pn_status_get(&st, 0x21), -3);
    CHECK(!pn_status_has(&st, 0x0A));
    CHECK_INT(pn_all_states_parse(all, 3, &st), 0);
    // A trailing partial triple is ignored.
    CHECK_INT(pn_all_states_parse(all, 9, &st), 1);

    // Round trip through the hex form.
    char hex[80] = "<RetSaanetValue>";
    for (size_t i = 0; i < sizeof(all); i++) {
        snprintf(hex + strlen(hex), 3, "%02x", all[i]);
    }
    strcat(hex, "</RetSaanetValue>");
    CHECK_INT(pn_ret_parse(hex, strlen(hex), raw, sizeof(raw), &rl), PN_RET_OK);
    CHECK_INT(rl, sizeof(all));
    CHECK_INT(pn_ret_parse(hex, strlen(hex), raw, 4, &rl), PN_RET_INVALID);
}

// ---- Local replies -----------------------------------------------------------------

static void test_http(void)
{
    pn_http_resp_t r;
    char a[] = "HTTP/1.1 200 OK\nContent-Type: text/xml\nContent-Length: 5\n\nhello";
    CHECK_INT(pn_http_parse(a, strlen(a), false, &r), 1);
    CHECK_INT(r.status, 200);
    CHECK_INT(r.body_len, 5);
    CHECK(memcmp(r.body, "hello", 5) == 0);
    // Not all there yet.
    CHECK_INT(pn_http_parse(a, strlen(a) - 2, false, &r), 0);
    CHECK_INT(pn_http_parse(a, 20, false, &r), 0);
    // A short body on a closed connection is taken as it is.
    CHECK_INT(pn_http_parse(a, strlen(a) - 2, true, &r), 1);
    CHECK_INT(r.body_len, 3);

    char b[] = "HTTP/1.0 500 Internal Server Error\r\nServer: x\r\n\r\nboom";
    CHECK_INT(pn_http_parse(b, strlen(b), false, &r), 0); // no length: read to the end
    CHECK_INT(pn_http_parse(b, strlen(b), true, &r), 1);
    CHECK_INT(r.status, 500);
    CHECK_INT(r.body_len, 4);

    char c[] = "HTTP/1.1 200 OK\nTransfer-Encoding: chunked\n\n4\nWiki\n5\r\npedia\r\n0\n\n";
    CHECK_INT(pn_http_parse(c, strlen(c) - 3, false, &r), 0);
    CHECK_INT(pn_http_parse(c, strlen(c), false, &r), 1);
    CHECK_INT(r.body_len, 9);
    CHECK(memcmp(r.body, "Wikipedia", 9) == 0);

    char d[] = "garbage\n\n";
    CHECK_INT(pn_http_parse(d, strlen(d), true, &r), -1);
    char e[] = "HTTP/1.1 2x0 OK\n\n";
    CHECK_INT(pn_http_parse(e, strlen(e), true, &r), -1);
    char f[] = "HTTP/1.1 200 OK\nContent-Length: 2";
    CHECK_INT(pn_http_parse(f, strlen(f), false, &r), 0);
    CHECK_INT(pn_http_parse(f, strlen(f), true, &r), -1);
    char g[] = "HTTP/1.1 200 OK\nTransfer-Encoding: chunked\n\nzz\n";
    CHECK_INT(pn_http_parse(g, strlen(g), true, &r), -1);
}

static void test_ssdp_xml(void)
{
    size_t len;
    char *m = check_read_file("fixtures/panasonic/ssdp_module.txt", &len);
    char *o = check_read_file("fixtures/panasonic/ssdp_other.txt", NULL);
    if (m && o) {
        CHECK(pn_ssdp_is_module(m, len));
        CHECK(!pn_ssdp_is_module(o, strlen(o)));
    }
    free(m);
    free(o);

    char *x = check_read_file("fixtures/panasonic/device.xml", &len);
    pn_module_info_t info;
    if (x) {
        CHECK(pn_device_xml_parse(x, len, &info));
        CHECK_STR(info.mac, "00000000ab01");
        CHECK_STR(info.model, "CZ-T006");
        CHECK_STR(info.firmware, "2.1.2");
        // Cut before the UDN: no MAC.
        const char *udn = strstr(x, "<UDN>");
        CHECK(!pn_device_xml_parse(x, (size_t)(udn - x) + 8, &info));
    }
    free(x);
    const char *bad = "<root><UDN>uuid:1234-notamac</UDN></root>";
    CHECK(!pn_device_xml_parse(bad, strlen(bad), &info));
}

// ---- Cloud JSON -------------------------------------------------------------------------

static void test_cloud_json(void)
{
    size_t len;
    char cp[64], rt[64];
    char *s = check_read_file("fixtures/panasonic/login.json", &len);
    if (s) {
        CHECK(pn_cloud_tokens(s, len, cp, sizeof(cp), rt, sizeof(rt)));
        CHECK_STR(cp, "cp-0000-example");
        CHECK_STR(rt, "rt-0000-example");
        CHECK(!pn_cloud_tokens(s, len, cp, 8, rt, sizeof(rt)));
    }
    free(s);
    CHECK(!pn_cloud_tokens("{\"CPToken\":\"\"}", 14, cp, sizeof(cp), rt, sizeof(rt)));
    CHECK(!pn_cloud_tokens("not json", 8, cp, sizeof(cp), rt, sizeof(rt)));

    s = check_read_file("fixtures/panasonic/error_token.json", &len);
    if (s) {
        CHECK_INT(pn_cloud_msg(s, len), PN_MSG_TOKEN);
    }
    free(s);
    s = check_read_file("fixtures/panasonic/error_offline.json", &len);
    if (s) {
        CHECK_INT(pn_cloud_msg(s, len), PN_MSG_OFFLINE);
    }
    free(s);
    const char *other = "{\"StateMsg\":\"something else\"}";
    CHECK_INT(pn_cloud_msg(other, strlen(other)), PN_MSG_OTHER);
    const char *refresh = "{\"StateMsg\":\"無效RefreshToken\"}";
    CHECK_INT(pn_cloud_msg(refresh, strlen(refresh)), PN_MSG_TOKEN);
    CHECK_INT(pn_cloud_msg("<html>", 6), PN_MSG_NONE);
    char msg[16];
    CHECK_INT((int)pn_cloud_msg_text(other, strlen(other), msg, sizeof(msg)), 14);
    CHECK_STR(msg, "something else");
    // Cut short at a character boundary: three 3-byte characters don't fit in 8.
    const char *cjk = "{\"StateMsg\":\"無效的\"}";
    CHECK_INT((int)pn_cloud_msg_text(cjk, strlen(cjk), msg, 8), 6);
    CHECK_STR(msg, "無效");
    CHECK_INT((int)pn_cloud_msg_text("<html>", 6, msg, sizeof(msg)), 0);
    CHECK_STR(msg, "");
    // The device list answers an expired session in plain text, not JSON.
    s = check_read_file("fixtures/panasonic/error_token_text.txt", &len);
    if (s) {
        CHECK_INT((int)len, 22);
        CHECK_INT(pn_cloud_msg(s, len), PN_MSG_TOKEN);
    }
    free(s);
    CHECK_INT(pn_cloud_msg("\"deviceOffline\"", 15), PN_MSG_OFFLINE);
    const char *busy = " Busy\r\n";
    CHECK_INT(pn_cloud_msg(busy, strlen(busy)), PN_MSG_OTHER);
    CHECK_INT((int)pn_cloud_msg_text(busy, strlen(busy), msg, sizeof(msg)), 4);
    CHECK_STR(msg, "Busy");
    CHECK_INT(pn_cloud_msg("", 0), PN_MSG_NONE);

    pn_status_t st;
    s = check_read_file("fixtures/panasonic/getinfo_dehumidifier.json", &len);
    if (s) {
        CHECK_INT(pn_cloud_info_parse(s, len, &st), 8); // 0x99 and the empty status are skipped
        CHECK_INT(pn_status_get(&st, 0x07), 62);
        CHECK_INT(pn_status_get(&st, 0x0E), 3);
        CHECK(!pn_status_has(&st, 0x02));
    }
    free(s);
    CHECK_INT(pn_cloud_info_parse("{}", 2, &st), -1);

    uint8_t codes[] = {0x00, 0x0E, 0x53};
    char body[256];
    size_t n = pn_cloud_info_body(codes, 3, body, sizeof(body));
    CHECK_STR(body, "[{\"DeviceID\":1,\"CommandTypes\":[{\"CommandType\":\"0x00\"},{\"CommandType\":\"0x0E\"},"
                    "{\"CommandType\":\"0x53\"}]}]");
    CHECK_INT(n, strlen(body));
    CHECK_INT(pn_cloud_info_body(codes, 3, body, 30), 0);

    char *login = pn_cloud_login_body("user@example.com", "pa\"ss");
    cJSON *j = cJSON_Parse(login);
    CHECK_STR(cJSON_GetObjectItem(j, "MemId")->valuestring, "user@example.com");
    CHECK_STR(cJSON_GetObjectItem(j, "PW")->valuestring, "pa\"ss");
    CHECK(cJSON_GetObjectItem(j, "AppToken") != NULL);
    cJSON_Delete(j);
    free(login);
}

// ---- Device list and profiles ----------------------------------------------------------------

static void check_devlist(pn_devlist_t *d)
{
    CHECK(d && pn_devlist_ok(d));
    if (!d) {
        return;
    }
    CHECK_INT(pn_devlist_count(d), 8);
    const pn_device_t *dev = find_dev(d, "00000000AB01");
    CHECK(dev != NULL);
    if (dev) {
        CHECK_STR(dev->name, "除濕機");
        CHECK_INT(dev->type, 4);
        CHECK_STR(dev->model_type, "GXW");
        CHECK_STR(dev->model, "F-Y24GX");
        CHECK_STR(dev->module, "CZ-T006");
        CHECK(strncmp(dev->auth, "00000000AB01", 12) == 0);
    }
    dev = find_dev(d, "00000000AB02");
    CHECK(dev && strcmp(dev->name, "Air \"Purifier\"") == 0);
    CHECK(find_dev(d, "Ab0+Cd1/Ef2=") != NULL);

    pn_profile_t p;
    CHECK(pn_devlist_profile(d, find_dev(d, "00000000AB01"), &p));
    CHECK_INT(p.mode_n, 7);
    CHECK_STR(p.mode_names[0], "連續除濕");
    CHECK_STR(p.mode_names[6], "濕度設定");
    CHECK_INT(p.fan.code, 0x0E);
    CHECK_INT(p.fan.auto_value, 0);
    CHECK_INT(p.fan.n, 3);
    CHECK_INT(p.fan.steps[0], 3); // quiet: by the speed names
    CHECK_INT(p.fan.steps[2], 1); // fastest
    CHECK(p.buzzer_inverted);
    CHECK_STR(p.name_fan, "風量");

    CHECK(pn_devlist_profile(d, find_dev(d, "00000000AB02"), &p));
    CHECK_INT(p.fan.code, 0x01);
    CHECK_INT(p.nanoe, 0x07);
    CHECK_INT(p.pm25, 0x50);

    CHECK(pn_devlist_profile(d, find_dev(d, "00-00-00-00-ab-03"), &p));
    CHECK_INT(p.fan.code, 0x02);
    CHECK_INT(p.fan.n, 7);
    CHECK_INT(p.climate_modes,
              KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN) | KB_MODE_BIT(KB_MODE_AUTO));
    CHECK_INT(p.swing_v.code, 0x11);
    CHECK_INT(p.swing_h.code, PN_NONE); // no automatic position listed
    CHECK_INT(p.outdoor, 0x21);

    // A heat exchanger, FY-ZY style: 0x15 modes, 0x56 fan, both temperatures.
    dev = find_dev(d, "00000000AB07");
    CHECK(dev && dev->type == PN_TYPE_ERV);
    CHECK(pn_kind_for_type(dev ? dev->type : 0) == KB_KIND_VENTILATOR);
    CHECK(pn_devlist_profile(d, dev, &p));
    CHECK_INT(p.mode_code, 0x15);
    CHECK_INT(p.mode_n, 3);
    CHECK_STR(p.mode_names[0], "全熱交換");
    CHECK_INT(p.fan.code, 0x56);
    CHECK_INT(p.fan.auto_value, 0);
    CHECK_INT(p.fan.n, 3);
    CHECK_INT(p.fan.steps[0], 1); // low
    CHECK_INT(p.fan.steps[1], 2); // medium
    CHECK_INT(p.fan.steps[2], 3); // high
    CHECK_INT(p.indoor, 0x04);
    CHECK_INT(p.outdoor, 0x05);

    // A fan: 12 speeds as a range, side-to-side oscillation at 0x05, a timer that is no speed.
    dev = find_dev(d, "00000000AB08");
    CHECK(dev && dev->type == PN_TYPE_FAN);
    CHECK(pn_kind_for_type(dev ? dev->type : 0) == KB_KIND_FAN);
    CHECK(pn_devlist_profile(d, dev, &p));
    CHECK_INT(p.fan.code, 0x02);
    CHECK_INT(p.fan.n, PN_MAX_STEPS);
    CHECK_INT(p.fan.steps[0], 1);
    CHECK_INT(p.fan.steps[PN_MAX_STEPS - 1], 12);
    CHECK_INT(p.swing_h.code, 0x05);
    CHECK_INT(p.swing_h.auto_value, 1);
    CHECK_INT(p.mode_code, 0x01);
    CHECK_INT(p.mode_n, 3);
    CHECK_STR(p.mode_names[2], "睡眠風");

    // No command list for this model: the reference's legacy codes.
    CHECK(!pn_devlist_profile(d, find_dev(d, "00000000AB06"), &p));
    CHECK_INT(p.fan.code, 0x0E);
    CHECK_INT(p.nanoe, 0x0D);
    CHECK_INT(p.pm25, 0x53);
}

static void test_devlist(void)
{
    static const size_t chunks[] = {1, 2, 3, 7, 64, 1000, 1 << 20};
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++) {
        pn_devlist_t *d = load_devlist("fixtures/panasonic/devices.json", chunks[i]);
        check_devlist(d);
        pn_devlist_free(d);
        d = load_devlist("fixtures/panasonic/devices_utf8.json", chunks[i]);
        check_devlist(d);
        pn_devlist_free(d);
    }

    // Truncated or failed replies are not a device list.
    size_t len;
    char *buf = check_read_file("fixtures/panasonic/devices_utf8.json", &len);
    if (buf) {
        for (size_t cut = 0; cut < len; cut += len / 37 + 1) {
            pn_devlist_t *d = pn_devlist_new();
            pn_devlist_feed(d, buf, cut);
            CHECK(!pn_devlist_ok(d));
            pn_devlist_free(d);
        }
        // Garbage must not crash it.
        pn_devlist_t *d = pn_devlist_new();
        pn_devlist_feed(d, "]]]}}}{{{[[[\"\\", 14);
        CHECK(!pn_devlist_ok(d));
        pn_devlist_free(d);
    }
    free(buf);
    const char *fail = "{\"State\":\"fail\",\"StateMsg\":\"x\",\"GwList\":[]}";
    pn_devlist_t *d = pn_devlist_new();
    pn_devlist_feed(d, fail, strlen(fail));
    CHECK(!pn_devlist_ok(d));
    pn_devlist_free(d);
    const char *empty = "{\"State\":\"success\",\"GwList\":[],\"CommandList\":[]}";
    d = pn_devlist_new();
    pn_devlist_feed(d, empty, strlen(empty));
    CHECK(pn_devlist_ok(d));
    CHECK_INT(pn_devlist_count(d), 0);
    pn_devlist_free(d);
}

static void test_fan_order(void)
{
    pn_fan_t f;
    cJSON *c = cJSON_Parse("{\"CommandType\":\"0x0e\",\"CommandName\":\"風量\",\"ParameterType\":\"enum\","
                           "\"Parameters\":[[\"自動\",0],[\"急速\",1],[\"標準\",2],[\"靜音\",3]]}");
    // The speed names order the steps. This is the GXW list, fastest
    // first by value.
    CHECK(pn_fan_from_command(c, &f));
    CHECK_INT(f.code, 0x0E);
    CHECK_INT(f.auto_value, 0);
    CHECK(f.ranked);
    CHECK_INT(f.n, 3);
    CHECK_INT(f.steps[0], 3);
    CHECK_INT(f.steps[1], 2);
    CHECK_INT(f.steps[2], 1);
    cJSON_Delete(c);

    // Names the vocabulary lacks: the value rules, 0 automatic and the
    // steps by value (the GXW model rule then turns them round, see
    // test_vocabulary).
    c = cJSON_Parse("{\"CommandType\":\"0x0e\",\"CommandName\":\"q\",\"ParameterType\":\"enum\","
                    "\"Parameters\":[[\"a\",0],[\"b\",1],[\"c\",2],[\"d\",3]]}");
    CHECK(pn_fan_from_command(c, &f));
    CHECK_INT(f.auto_value, 0);
    CHECK(!f.ranked);
    CHECK_INT(f.n, 3);
    CHECK_INT(f.steps[0], 1);
    CHECK_INT(f.steps[2], 3);
    cJSON_Delete(c);

    // A value named automatic wins over the value rule, and unranked
    // speeds go by value.
    c = cJSON_Parse("{\"CommandType\":\"0x01\",\"CommandName\":\"x\",\"ParameterType\":\"enum\","
                    "\"Parameters\":[[\"Auto\",9],[\"a\",4],[\"b\",6],[\"c\",5]]}");
    CHECK(pn_fan_from_command(c, &f));
    CHECK_INT(f.auto_value, 9);
    CHECK_INT(f.n, 3);
    CHECK_INT(f.steps[0], 4);
    CHECK_INT(f.steps[1], 5);
    CHECK_INT(f.steps[2], 6);
    cJSON_Delete(c);

    // Every speed named: 0 is a speed like the others, not automatic.
    c = cJSON_Parse("{\"CommandType\":\"0x02\",\"CommandName\":\"x\",\"ParameterType\":\"enum\","
                    "\"Parameters\":[[\"強\",2],[\"微風\",0],[\"中\",1]]}");
    CHECK(pn_fan_from_command(c, &f));
    CHECK_INT(f.auto_value, -1);
    CHECK_INT(f.n, 3);
    CHECK_INT(f.steps[0], 0);
    CHECK_INT(f.steps[1], 1);
    CHECK_INT(f.steps[2], 2);
    cJSON_Delete(c);

    // Numbered steps sort by number, and string values parse.
    c = cJSON_Parse("{\"CommandType\":\"0x02\",\"CommandName\":\"風量\",\"ParameterType\":\"enum\","
                    "\"Parameters\":[[\"3\",\"30\"],[\"1\",\"10\"],[\" 2 \",\"20\"]]}");
    CHECK(pn_fan_from_command(c, &f));
    CHECK_INT(f.auto_value, -1);
    CHECK_INT(f.steps[0], 10);
    CHECK_INT(f.steps[1], 20);
    CHECK_INT(f.steps[2], 30);
    cJSON_Delete(c);

    // Only an automatic value, or not an enum: no fan speed.
    c = cJSON_Parse("{\"CommandType\":\"0x02\",\"ParameterType\":\"enum\",\"Parameters\":[[\"自動\",0]]}");
    CHECK(!pn_fan_from_command(c, &f));
    cJSON_Delete(c);
    c = cJSON_Parse("{\"CommandType\":\"0x02\",\"ParameterType\":\"range\",\"Parameters\":[[\"Min\",0],[\"Max\",3]]}");
    CHECK(!pn_fan_from_command(c, &f));
    cJSON_Delete(c);
}

static void test_profile_json(void)
{
    pn_profile_t p, q;
    profile_of("fixtures/panasonic/devices_utf8.json", "00000000AB01", &p, NULL);
    cJSON *j = pn_profile_to_json(&p);
    CHECK(pn_profile_from_json(j, PN_TYPE_DEHUMIDIFIER, &q));
    CHECK(memcmp(&p, &q, sizeof(p)) == 0);

    // Keys a later version adds are ignored; a newer version is still read.
    cJSON_ReplaceItemInObject(j, "v", cJSON_CreateNumber(7));
    cJSON_AddStringToObject(j, "future_key", "x");
    CHECK(pn_profile_from_json(j, PN_TYPE_DEHUMIDIFIER, &q));
    CHECK(memcmp(&p, &q, sizeof(p)) == 0);
    cJSON_Delete(j);

    profile_of("fixtures/panasonic/devices_utf8.json", "00-00-00-00-ab-03", &p, NULL);
    j = pn_profile_to_json(&p);
    CHECK(pn_profile_from_json(j, PN_TYPE_CLIMATE, &q));
    CHECK(memcmp(&p, &q, sizeof(p)) == 0);
    cJSON_Delete(j);

    profile_of("fixtures/panasonic/devices_utf8.json", "00000000AB02", &p, NULL);
    j = pn_profile_to_json(&p);
    CHECK(pn_profile_from_json(j, PN_TYPE_AIR_PURIFIER, &q));
    CHECK(memcmp(&p, &q, sizeof(p)) == 0);
    cJSON_Delete(j);

    // Missing or broken: the default profile.
    CHECK(!pn_profile_from_json(NULL, PN_TYPE_AIR_PURIFIER, &q));
    CHECK_INT(q.fan.code, 0x0E);
    j = cJSON_Parse("{\"v\":1,\"fan\":{\"c\":300,\"s\":[1]},\"nanoe\":\"x\",\"hum\":{\"c\":4,\"v\":[0,1],\"p\":[40]}}");
    CHECK(pn_profile_from_json(j, PN_TYPE_DEHUMIDIFIER, &q));
    CHECK_INT(q.fan.code, PN_NONE);
    CHECK_INT(q.nanoe, PN_NONE);
    CHECK_INT(q.hum_n, 1);
    cJSON_Delete(j);

    // The unit document.
    pn_unit_cfg_t u, v;
    memset(&u, 0, sizeof(u));
    strcpy(u.gwid, "00000000AB01");
    strcpy(u.auth, "00000000AB01000000");
    strcpy(u.ip, "192.0.2.10");
    strcpy(u.model, "F-Y24GX");
    strcpy(u.module, "CZ-T006");
    strcpy(u.fw, "2.1.2");
    u.type = PN_TYPE_DEHUMIDIFIER;
    profile_of("fixtures/panasonic/devices_utf8.json", "00000000AB01", &u.prof, NULL);
    j = pn_unit_cfg_json(&u);
    cJSON_AddStringToObject(j, "unknown", "kept by kb_core");
    CHECK(pn_unit_cfg_read(j, &v));
    CHECK_STR(v.gwid, u.gwid);
    CHECK_STR(v.mac, "00000000ab01");
    CHECK_STR(v.ip, "192.0.2.10");
    CHECK_STR(v.fw, "2.1.2");
    CHECK_INT(v.type, PN_TYPE_DEHUMIDIFIER);
    CHECK(memcmp(&u.prof, &v.prof, sizeof(u.prof)) == 0);
    cJSON_Delete(j);
    j = cJSON_Parse("{\"type\":4}");
    CHECK(!pn_unit_cfg_read(j, &v));
    cJSON_Delete(j);

    // A model with built-in Wi-Fi: no MAC address, so no local module, and
    // its GWID goes back to the cloud exactly as it came.
    strcpy(u.gwid, "Ab0+Cd1/Ef2=");
    u.ip[0] = '\0';
    u.type = PN_TYPE_CLIMATE;
    profile_of("fixtures/panasonic/devices.json", "Ab0+Cd1/Ef2=", &u.prof, NULL);
    j = pn_unit_cfg_json(&u);
    CHECK(pn_unit_cfg_read(j, &v));
    CHECK_STR(v.gwid, "Ab0+Cd1/Ef2=");
    CHECK_STR(v.mac, "");
    CHECK_INT(pn_kind_for_type(v.type), KB_KIND_CLIMATE);
    cJSON_Delete(j);
}

// A GWID or Auth that doesn't fit is marked: cut short, the cloud wouldn't know it.
static void test_long_ids(void)
{
    char gwid[PN_GWID_LEN + 1], auth[PN_AUTH_LEN + 1], json[1024];
    for (int i = 0; i < 4; i++) {
        size_t gl = PN_GWID_LEN - 1 + (i & 1), al = PN_AUTH_LEN - 1 + (i >> 1);
        memset(gwid, 'g', gl);
        gwid[gl] = '\0';
        memset(auth, 'a', al);
        auth[al] = '\0';
        int n = snprintf(json, sizeof(json),
                         "{\"State\":\"success\",\"GwList\":[{\"GWID\":\"%s\",\"Auth\":\"%s\",\"DeviceType\":\"1\"}],"
                         "\"CommandList\":[]}",
                         gwid, auth);
        pn_devlist_t *d = pn_devlist_new();
        pn_devlist_feed(d, json, (size_t)n);
        CHECK(pn_devlist_ok(d));
        CHECK_INT(pn_devlist_count(d), 1);
        const pn_device_t *dev = pn_devlist_get(d, 0);
        CHECK(dev && dev->cut == (i != 0));
        if (i == 0) {
            CHECK_STR(dev->gwid, gwid);
            CHECK_STR(dev->auth, auth);
        }
        pn_devlist_free(d);
    }
}

// ---- Kinds ------------------------------------------------------------------------------------

static void test_climate(void)
{
    pn_profile_t p;
    profile_of("fixtures/panasonic/devices_utf8.json", "00-00-00-00-ab-03", &p, NULL);
    pn_status_t st;
    pn_status_clear(&st);
    pn_status_set(&st, 0x00, 1);
    pn_status_set(&st, 0x01, 3); // auto
    pn_status_set(&st, 0x03, 26);
    pn_status_set(&st, 0x04, 28);
    pn_status_set(&st, 0x21, (uint16_t)-2);
    pn_status_set(&st, 0x02, 7); // the fastest of 7 steps
    pn_status_set(&st, 0x11, 0); // swinging
    pn_status_set(&st, 0x08, 1);
    pn_status_set(&st, 0x1A, 0);

    kb_caps_t caps;
    kb_state_t s;
    kb_state_init(&s);
    pn_caps(&p, &st, &caps);
    pn_state(&p, &st, &s);
    CHECK(caps.room_temp);
    CHECK(caps.outdoor_temp);
    CHECK(caps.fan_control && caps.fan_auto && !caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 5);
    CHECK(caps.swing_v && !caps.swing_h);
    CHECK_FLOAT(caps.setpoint_min, 16);
    CHECK_FLOAT(caps.setpoint_max, 30);
    CHECK_FLOAT(caps.setpoint_step, 1);
    CHECK_INT(caps.features, KB_FEAT_NANOE | KB_FEAT_POWERFUL);
    CHECK(!(caps.modes & KB_MODE_BIT(KB_MODE_HEAT)));
    CHECK(s.power);
    CHECK_INT(s.mode, KB_MODE_AUTO);
    CHECK_FLOAT(kb_state_setpoint(&s), 26);
    CHECK_FLOAT(s.setpoint[KB_MODE_FAN], NAN);
    CHECK_FLOAT(s.room_temp, 28);
    CHECK_FLOAT(s.outdoor_temp, -2);
    CHECK_INT(s.fan, KB_FAN_L5);
    CHECK(s.swing_v);
    CHECK_INT(s.features, KB_FEAT_NANOE);
    CHECK_INT(s.pm25, -1);

    // Seven steps on five levels: 1..7 -> 1,2,2,3,4,4,5 (rounded), and back.
    int expect[7] = {1, 2, 2, 3, 4, 4, 5};
    for (int v = 1; v <= 7; v++) {
        pn_status_set(&st, 0x02, (uint16_t)v);
        pn_state(&p, &st, &s);
        CHECK_INT(s.fan, KB_FAN_LEVEL(expect[v - 1]));
    }
    pn_status_set(&st, 0x02, 0);
    pn_state(&p, &st, &s);
    CHECK_INT(s.fan, KB_FAN_AUTO);
    pn_status_set(&st, 0x02, 42); // unknown: unchanged
    pn_state(&p, &st, &s);
    CHECK_INT(s.fan, KB_FAN_AUTO);

    // Off, cooling, with an implausible room temperature.
    pn_status_set(&st, 0x00, 0);
    pn_status_set(&st, 0x01, 0);
    pn_status_set(&st, 0x04, 0x7FFF);
    pn_state(&p, &st, &s);
    CHECK(!s.power);
    CHECK_INT(s.mode, KB_MODE_COOL);
    CHECK_FLOAT(s.room_temp, NAN);

    kb_change_t c;
    pn_write_t w[16];
    kb_change_init(&c);
    c.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN;
    c.power = true;
    c.mode = KB_MODE_COOL;
    c.setpoint = 25.6f;
    c.fan = KB_FAN_L3;
    int n = pn_writes(&p, &s, &c, w, 16);
    CHECK_INT(n, 4);
    CHECK_INT(w[0].code, 0x00);
    CHECK_INT(w[0].value, 1);
    CHECK_INT(w[1].code, 0x01);
    CHECK_INT(w[1].value, 0);
    CHECK_INT(w[2].code, 0x03);
    CHECK_INT(w[2].value, 26);
    CHECK_INT(w[3].code, 0x02);
    CHECK_INT(w[3].value, 4); // level 3 of 5 -> the middle of 7 steps

    // Heat is not offered by this model; setpoints are clamped; power off last.
    kb_change_init(&c);
    c.mask = KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_POWER | KB_CHG_SWING_V | KB_CHG_FEATURES | KB_CHG_SWING_H;
    c.mode = KB_MODE_HEAT;
    c.setpoint = 40;
    c.power = false;
    c.swing_v = false;
    c.swing_h = true;
    c.feature_mask = KB_FEAT_POWERFUL | KB_FEAT_ECONO;
    c.feature_values = KB_FEAT_POWERFUL;
    n = pn_writes(&p, &s, &c, w, 16);
    CHECK_INT(n, 4);
    CHECK_INT(w[0].code, 0x03);
    CHECK_INT(w[0].value, 30);
    CHECK_INT(w[1].code, 0x11);
    CHECK_INT(w[1].value, 1);
    CHECK_INT(w[2].code, 0x1A);
    CHECK_INT(w[2].value, 1);
    CHECK_INT(w[3].code, 0x00);
    CHECK_INT(w[3].value, 0);
    CHECK_INT(pn_writes(&p, &s, &c, w, 2), 2);

    uint8_t codes[16];
    n = pn_status_codes(&p, codes, 16);
    CHECK_INT(n, 9); // 00 01 03 04 21 02 11 08 1A
    pn_status_clear(&st);
    CHECK(!pn_status_useful(&p, &st));
    pn_status_set(&st, 0x04, 20);
    CHECK(pn_status_useful(&p, &st));

    // Without a command list: all five modes, no fan, 16..30.
    pn_profile_default(PN_TYPE_CLIMATE, &p);
    pn_caps(&p, NULL, &caps);
    CHECK_INT(caps.modes, 0x1F);
    CHECK(!caps.fan_control);
    CHECK(!caps.outdoor_temp);
    kb_change_init(&c);
    c.mask = KB_CHG_MODE | KB_CHG_FAN;
    c.mode = KB_MODE_HEAT;
    c.fan = KB_FAN_L2;
    n = pn_writes(&p, &s, &c, w, 16);
    CHECK_INT(n, 1);
    CHECK_INT(w[0].value, 4);
    CHECK_INT(pn_status_codes(&p, codes, 16), 4);
}

static void test_dehumidifier(void)
{
    pn_profile_t p;
    profile_of("fixtures/panasonic/devices.json", "00000000AB01", &p, NULL);
    size_t len;
    char *s = check_read_file("fixtures/panasonic/getinfo_dehumidifier.json", &len);
    pn_status_t st;
    if (!s) {
        return;
    }
    pn_cloud_info_parse(s, len, &st);
    free(s);

    kb_caps_t caps;
    kb_state_t k;
    kb_state_init(&k);
    pn_caps(&p, &st, &caps);
    pn_state(&p, &st, &k);
    CHECK_INT(caps.modes, 7);
    CHECK_STR(caps.mode_names[4], "衣物乾燥");
    CHECK_INT(caps.fan_levels, 3);
    CHECK(caps.fan_auto);
    CHECK(caps.humidity);
    CHECK_INT(caps.target_humidity_min, 40);
    CHECK_INT(caps.target_humidity_max, 70);
    CHECK_INT(caps.target_humidity_step, 5);
    CHECK_INT(caps.features, KB_FEAT_BUZZER | KB_FEAT_NANOE);
    CHECK(!caps.pm25);
    CHECK(k.power);
    CHECK_INT(k.mode, 4);
    CHECK_FLOAT(k.target_humidity, 55);
    CHECK_FLOAT(k.humidity, 62);
    CHECK(!k.tank_full);
    CHECK_INT(k.fan, KB_FAN_L1); // 3 = quiet, the slowest
    CHECK_INT(k.features, KB_FEAT_BUZZER | KB_FEAT_NANOE); // buzzer 0 = on
    CHECK_INT(kb_activity(KB_KIND_DEHUMIDIFIER, &k), KB_ACT_DRYING);

    pn_status_set(&st, 0x0A, 1);
    pn_status_set(&st, 0x18, 1);
    pn_status_set(&st, 0x0E, 1);
    pn_state(&p, &st, &k);
    CHECK(k.tank_full);
    CHECK_INT(k.features, KB_FEAT_NANOE);
    CHECK_INT(k.fan, KB_FAN_L3);

    kb_change_t c;
    pn_write_t w[16];
    kb_change_init(&c);
    c.mask = KB_CHG_TARGET_HUMIDITY | KB_CHG_MODE | KB_CHG_FAN | KB_CHG_FEATURES;
    c.target_humidity = 57;
    c.mode = 1;
    c.fan = KB_FAN_AUTO;
    c.feature_mask = KB_FEAT_BUZZER;
    c.feature_values = KB_FEAT_BUZZER;
    int n = pn_writes(&p, &k, &c, w, 16);
    CHECK_INT(n, 4);
    CHECK_INT(w[0].code, 0x01);
    CHECK_INT(w[0].value, 1);
    CHECK_INT(w[1].code, 0x0E);
    CHECK_INT(w[1].value, 0);
    CHECK_INT(w[2].code, 0x18);
    CHECK_INT(w[2].value, 0); // inverted: 0 = buzzer on
    CHECK_INT(w[3].code, 0x04);
    CHECK_INT(w[3].value, 3); // 55%

    kb_change_init(&c);
    c.mask = KB_CHG_MODE | KB_CHG_FAN | KB_CHG_SETPOINT;
    c.mode = 9;
    c.fan = KB_FAN_QUIET;
    c.setpoint = 20;
    n = pn_writes(&p, &k, &c, w, 16);
    CHECK_INT(n, 1);
    CHECK_INT(w[0].value, 3);
    c.fan = KB_FAN_L5; // above the top level: the fastest
    n = pn_writes(&p, &k, &c, w, 16);
    CHECK_INT(w[0].value, 1);

    uint8_t codes[16];
    n = pn_status_codes(&p, codes, 16);
    CHECK_INT(n, 8); // 00 01 0E 18 0D 04 07 0A

    // The reference's defaults without a command list.
    pn_profile_default(PN_TYPE_DEHUMIDIFIER, &p);
    CHECK_INT(p.mode_n, 0);
    CHECK_INT(p.hum_n, 7);
    CHECK_INT(p.hum_pct[6], 70);
    pn_caps(&p, NULL, &caps);
    CHECK_INT(caps.modes, 0);
    CHECK_INT(caps.fan_levels, 3);
}

static void test_purifier(void)
{
    pn_profile_t p;
    profile_of("fixtures/panasonic/devices_utf8.json", "00000000AB02", &p, NULL);
    pn_status_t st;
    pn_status_clear(&st);
    pn_status_set(&st, 0x00, 1);
    pn_status_set(&st, 0x01, 0);
    pn_status_set(&st, 0x07, 1);
    pn_status_set(&st, 0x50, 23);
    pn_status_set(&st, 0x53, 2); // the PM2.5 level, not the reading

    kb_caps_t caps;
    kb_state_t k;
    kb_state_init(&k);
    pn_caps(&p, &st, &caps);
    pn_state(&p, &st, &k);
    CHECK(caps.fan_auto);
    CHECK_INT(caps.fan_levels, 3);
    CHECK(caps.pm25);
    CHECK_INT(caps.features, KB_FEAT_NANOE);
    CHECK_INT(caps.modes, 0);
    CHECK(k.power);
    CHECK_INT(k.fan, KB_FAN_AUTO);
    CHECK_INT(k.pm25, 23);
    CHECK_INT(k.features, KB_FEAT_NANOE);

    kb_change_t c;
    pn_write_t w[8];
    kb_change_init(&c);
    c.mask = KB_CHG_FAN | KB_CHG_FEATURES;
    c.fan = KB_FAN_L1;
    c.feature_mask = KB_FEAT_NANOE;
    c.feature_values = 0;
    int n = pn_writes(&p, &k, &c, w, 8);
    CHECK_INT(n, 2);
    CHECK_INT(w[0].code, 0x01);
    CHECK_INT(w[0].value, 1); // quiet
    CHECK_INT(w[1].code, 0x07);
    CHECK_INT(w[1].value, 0);

    uint8_t codes[8];
    n = pn_status_codes(&p, codes, 8);
    CHECK_INT(n, 4);
    CHECK_INT(codes[3], 0x50);

    // The legacy purifier: 0x0E fan with 0 auto and 3/2/1 slowest first.
    pn_profile_default(PN_TYPE_AIR_PURIFIER, &p);
    pn_status_clear(&st);
    pn_status_set(&st, 0x0E, 3);
    pn_status_set(&st, 0x53, 1200);
    pn_state(&p, &st, &k);
    CHECK_INT(k.fan, KB_FAN_L1);
    CHECK_INT(k.pm25, 999);
    kb_change_init(&c);
    c.mask = KB_CHG_FAN;
    c.fan = KB_FAN_L3;
    n = pn_writes(&p, &k, &c, w, 8);
    CHECK_INT(n, 1);
    CHECK_INT(w[0].value, 1);
}

// Heat exchangers. The reference has no captured command list for one, so
// these lists are synthesized from its accessory: the FY-ZY codes, and
// TaiSEIA's generic registers. Single quotes stand for double quotes.
static cJSON *parse_q(const char *text)
{
    char *t = strdup(text);
    for (char *q = t; *q; q++) {
        if (*q == '\'') {
            *q = '"';
        }
    }
    cJSON *j = cJSON_Parse(t);
    free(t);
    CHECK(j != NULL);
    return j;
}

static void list_profile(const char *list, int type, pn_profile_t *p)
{
    pn_model_acc_t acc;
    pn_acc_init(&acc);
    cJSON *a = parse_q(list);
    const cJSON *it;
    cJSON_ArrayForEach(it, a)
    {
        pn_acc_add(&acc, it);
    }
    cJSON_Delete(a);
    pn_profile_resolve(&acc, type, p);
}

// Air conditioners list the fan speed and the louvres as a range with an
// automatic value, "rangeA".
#define AC_RANGE(code, name, max)                                                                                      \
    "{'CommandType':'" code "','CommandName':'" name "','ParameterType':'rangeA','Parameters':[['Auto',0],['Min',1],"  \
    "['Max'," max "]]}"

static void test_climate_ranges(void)
{
    pn_profile_t p, q;
    list_profile("[{'CommandType':'0x00','CommandName':'電源','ParameterType':'enum','Parameters':[['停止',0],['運轉',1]]},"
                 "{'CommandType':'0x03','CommandName':'溫度設定','ParameterType':'range','Parameters':[['Min',16],['Max',30]]},"
                 AC_RANGE("0x02", "風量", "5") "," AC_RANGE("0x0f", "上下風向", "5") "," AC_RANGE("0x11", "左右風向", "7") "]",
                 PN_TYPE_CLIMATE, &p);
    CHECK_INT(p.fan.code, 0x02);
    CHECK_INT(p.fan.auto_value, 0);
    CHECK_INT(p.fan.n, 5);
    CHECK_INT(p.fan.steps[0], 1);
    CHECK_INT(p.fan.steps[4], 5);
    CHECK_INT(p.swing_v.code, 0x0F);
    CHECK_INT(p.swing_v.auto_value, 0);
    CHECK_INT(p.swing_v.fixed_value, 1);
    CHECK_INT(p.swing_h.code, 0x11);
    CHECK_INT(p.sp_min, 16);
    CHECK_INT(p.sp_max, 30);
    cJSON *j = pn_profile_to_json(&p); // as the unit document keeps it
    CHECK(pn_profile_from_json(j, PN_TYPE_CLIMATE, &q));
    cJSON_Delete(j);
    CHECK(memcmp(&p, &q, sizeof(p)) == 0);

    pn_status_t st;
    pn_status_clear(&st);
    pn_status_set(&st, 0x00, 1);
    pn_status_set(&st, 0x01, 0);
    pn_status_set(&st, 0x02, 0); // automatic
    pn_status_set(&st, 0x0F, 0); // swinging
    pn_status_set(&st, 0x11, 4);
    kb_caps_t caps;
    kb_state_t k;
    kb_state_init(&k);
    pn_caps(&q, &st, &caps);
    pn_state(&q, &st, &k);
    CHECK(caps.fan_control && caps.fan_auto);
    CHECK_INT(caps.fan_levels, 5);
    CHECK(caps.swing_v && caps.swing_h);
    CHECK_INT(k.fan, KB_FAN_AUTO);
    CHECK(k.swing_v && !k.swing_h);

    kb_change_t c;
    pn_write_t w[8];
    kb_change_init(&c);
    c.mask = KB_CHG_FAN | KB_CHG_SWING_V | KB_CHG_SWING_H;
    c.fan = KB_FAN_L3;
    c.swing_v = false;
    c.swing_h = true;
    CHECK_INT(pn_writes(&q, &k, &c, w, 8), 3);
    CHECK_INT(w[0].code, 0x02);
    CHECK_INT(w[0].value, 3);
    CHECK_INT(w[1].code, 0x0F);
    CHECK_INT(w[1].value, 1);
    CHECK_INT(w[2].code, 0x11);
    CHECK_INT(w[2].value, 0);

    // Names the vocabulary lacks: the codes tell the louvres apart. A
    // range without an automatic value only has positions.
    list_profile("[" AC_RANGE("0x0f", "x", "5") ","
                 "{'CommandType':'0x11','CommandName':'y','ParameterType':'range','Parameters':[['Min',1],['Max',7]]}]",
                 PN_TYPE_CLIMATE, &p);
    CHECK_INT(p.swing_v.code, 0x0F);
    CHECK_INT(p.swing_h.code, PN_NONE);
}

static void erv_profile(const char *list, pn_profile_t *p)
{
    list_profile(list, PN_TYPE_ERV, p);
}

#define ERV_POWER "{'CommandType':'0x00','CommandName':'電源','ParameterType':'enum','Parameters':[['關',0],['開',1]]}"
#define ERV_FYZY                                                                                                      \
    "[" ERV_POWER ","                                                                                                 \
    "{'CommandType':'0x15','CommandName':'換氣模式','ParameterType':'enum','Parameters':[['自動',0],['全熱交換',1],['普通換氣',2]]}," \
    "{'CommandType':'0x56','CommandName':'送風','ParameterType':'enum','Parameters':[['自動',0],['弱',1],['強',3],['中',2]]}," \
    "{'CommandType':'0x04','CommandName':'室內溫度','ParameterType':'','Parameters':[]},"                          \
    "{'CommandType':'0x05','CommandName':'室外溫度','ParameterType':'','Parameters':[]}]"

static void test_ventilator(void)
{
    pn_profile_t p;
    // FY-ZY: no command named for air volume, so the fan is the enum at
    // 0x56, ordered by speed name; the mode is the one named ventilation.
    erv_profile(ERV_FYZY, &p);
    CHECK(p.from_list);
    CHECK_INT(p.fan.code, 0x56);
    CHECK_INT(p.fan.auto_value, 0);
    CHECK_INT(p.fan.n, 3);
    CHECK_INT(p.fan.steps[0], 1);
    CHECK_INT(p.fan.steps[1], 2);
    CHECK_INT(p.fan.steps[2], 3);
    CHECK_INT(p.mode_code, 0x15);
    CHECK_INT(p.mode_n, 3);
    CHECK_STR(p.mode_names[1], "全熱交換");
    CHECK_INT(p.indoor, 0x04);
    CHECK_INT(p.outdoor, 0x05);
    // The command list's own names, for Home and Home Assistant.
    CHECK_STR(p.name_fan, "送風");
    CHECK_STR(p.name_indoor, "室內溫度");
    CHECK_STR(p.name_outdoor, "室外溫度");
    CHECK_STR(p.name_pm25, "");

    pn_status_t st;
    pn_status_clear(&st);
    pn_status_set(&st, 0x00, 1);
    pn_status_set(&st, 0x15, 1);
    pn_status_set(&st, 0x56, 0);
    pn_status_set(&st, 0x04, 24);
    pn_status_set(&st, 0x05, (uint16_t)-3);
    kb_caps_t caps;
    kb_state_t k;
    kb_state_init(&k);
    pn_caps(&p, &st, &caps);
    pn_state(&p, &st, &k);
    CHECK_INT(caps.modes, 3);
    CHECK_STR(caps.mode_names[2], "普通換氣");
    CHECK(caps.fan_control);
    CHECK(caps.fan_auto);
    CHECK_INT(caps.fan_levels, 3);
    CHECK(caps.room_temp);
    CHECK(caps.outdoor_temp);
    CHECK(!caps.humidity);
    CHECK_INT(caps.features, 0);
    CHECK(k.power);
    CHECK_INT(k.mode, 1);
    CHECK_INT(k.fan, KB_FAN_AUTO);
    CHECK_FLOAT(k.room_temp, 24);
    CHECK_FLOAT(k.outdoor_temp, -3);
    CHECK_INT(kb_activity(KB_KIND_VENTILATOR, &k), KB_ACT_FAN);

    pn_status_set(&st, 0x56, 3);
    pn_status_set(&st, 0x05, 300); // out of range
    pn_state(&p, &st, &k);
    CHECK_INT(k.fan, KB_FAN_L3);
    CHECK(isnan(k.outdoor_temp));

    uint8_t codes[16];
    int n = pn_status_codes(&p, codes, 16);
    CHECK_INT(n, 5);
    CHECK_INT(codes[1], 0x15);
    CHECK_INT(codes[2], 0x56);

    kb_change_t c;
    pn_write_t w[8];
    kb_change_init(&c);
    c.mask = KB_CHG_MODE | KB_CHG_FAN;
    c.mode = 2;
    c.fan = KB_FAN_L1;
    n = pn_writes(&p, &k, &c, w, 8);
    CHECK_INT(n, 2);
    CHECK_INT(w[0].code, 0x15);
    CHECK_INT(w[0].value, 2);
    CHECK_INT(w[1].code, 0x56);
    CHECK_INT(w[1].value, 1); // low
    kb_change_init(&c);
    c.mask = KB_CHG_FAN | KB_CHG_POWER;
    c.fan = KB_FAN_AUTO;
    c.power = false;
    n = pn_writes(&p, &k, &c, w, 8);
    CHECK_INT(n, 2);
    CHECK_INT(w[0].code, 0x56);
    CHECK_INT(w[0].value, 0);
    CHECK_INT(w[1].code, 0x00); // power off goes last
    CHECK_INT(w[1].value, 0);

    // The profile survives the unit document; one stored before ventilators
    // were known has no indoor reading.
    pn_profile_t q;
    cJSON *j = pn_profile_to_json(&p);
    CHECK(pn_profile_from_json(j, PN_TYPE_ERV, &q));
    CHECK(memcmp(&p, &q, sizeof(p)) == 0);
    cJSON_DeleteItemFromObject(j, "indoor");
    CHECK(pn_profile_from_json(j, PN_TYPE_ERV, &q));
    CHECK_INT(q.indoor, PN_NONE);
    CHECK_INT(q.outdoor, 0x05);
    // One stored before the command list's names were kept has none, and
    // the platforms fall back to their own names.
    CHECK(cJSON_GetObjectItemCaseSensitive(j, "names") != NULL);
    cJSON_DeleteItemFromObject(j, "names");
    CHECK(pn_profile_from_json(j, PN_TYPE_ERV, &q));
    CHECK_STR(q.name_outdoor, "");
    CHECK_INT(q.fan.code, 0x56);
    pn_caps(&q, &st, &caps);
    CHECK_STR(caps.name_outdoor, "");
    pn_caps(&p, &st, &caps);
    CHECK_STR(caps.name_room, "室內溫度");
    CHECK_STR(caps.name_fan, "送風");
    cJSON_Delete(j);

    // TaiSEIA's registers: the fan speed at 0x02 (here without an automatic
    // value), the operating mode at 0x01 and the indoor temperature at 0x04.
    erv_profile("[" ERV_POWER ","
                "{'CommandType':'0x02','CommandName':'風量模式','ParameterType':'enum','Parameters':[['低',1],['中',2],['高',3]]},"
                "{'CommandType':'0x01','CommandName':'運轉模式','ParameterType':'enum','Parameters':[['熱交換',0],['普通',1]]},"
                "{'CommandType':'0x04','CommandName':'溫度','ParameterType':'','Parameters':[]}]",
                &p);
    CHECK_INT(p.fan.code, 0x02);
    CHECK_INT(p.fan.auto_value, -1);
    CHECK_INT(p.fan.n, 3);
    CHECK_INT(p.mode_code, 0x01);
    CHECK_INT(p.mode_n, 2);
    CHECK_STR(p.mode_names[0], "熱交換");
    CHECK_INT(p.indoor, 0x04);
    CHECK_INT(p.outdoor, PN_NONE);
    pn_caps(&p, NULL, &caps);
    CHECK(!caps.fan_auto);
    CHECK(!caps.outdoor_temp);

    // Names the vocabulary lacks: the codes decide indoor and outdoor; a
    // setting is no reading and no mode.
    erv_profile("[" ERV_POWER ","
                "{'CommandType':'0x04','CommandName':'B','ParameterType':'','Parameters':[]},"
                "{'CommandType':'0x05','CommandName':'A','ParameterType':'range','Parameters':[['Min',16],['Max',30]]},"
                "{'CommandType':'0x15','CommandName':'C','ParameterType':'range','Parameters':[['Min',16],['Max',30]]}]",
                &p);
    CHECK_INT(p.indoor, 0x04);
    CHECK_STR(p.name_indoor, "B");
    CHECK_INT(p.outdoor, PN_NONE);
    CHECK_STR(p.name_outdoor, "");
    CHECK_INT(p.mode_code, PN_NONE);
    CHECK_INT(p.fan.code, PN_NONE);

    CHECK(p.by_codes);

    // Names decide where they say: indoor and outdoor by their words, and
    // a reading not named for a temperature is none.
    erv_profile("[" ERV_POWER ","
                "{'CommandType':'0x04','CommandName':'室外溫度','ParameterType':'','Parameters':[]},"
                "{'CommandType':'0x05','CommandName':'室內溫度','ParameterType':'','Parameters':[]},"
                "{'CommandType':'0x56','CommandName':'送風','ParameterType':'enum','Parameters':[['弱',1],['強',2]]}]",
                &p);
    CHECK(!p.by_codes);
    CHECK_INT(p.indoor, 0x05);
    CHECK_INT(p.outdoor, 0x04);
    CHECK_STR(p.name_outdoor, "室外溫度");
    erv_profile("[" ERV_POWER ","
                "{'CommandType':'0x04','CommandName':'CO2','ParameterType':'','Parameters':[]},"
                "{'CommandType':'0x02','CommandName':'風量','ParameterType':'enum','Parameters':[['弱',1],['強',2]]}]",
                &p);
    CHECK_INT(p.indoor, PN_NONE);
    CHECK_INT(p.fan.code, 0x02);

    // Without a command list, power only, as in the reference.
    pn_profile_default(PN_TYPE_ERV, &p);
    CHECK_INT(p.fan.code, PN_NONE);
    CHECK_INT(p.mode_code, PN_NONE);
    CHECK_INT(p.indoor, PN_NONE);
    pn_caps(&p, NULL, &caps);
    CHECK(!caps.fan_control);
    CHECK_INT(caps.modes, 0);
    CHECK(!caps.room_temp);
    n = pn_status_codes(&p, codes, 16);
    CHECK_INT(n, 1);
}

// ---- Fans --------------------------------------------------------------------------
//
// No real fan command list has been captured; these follow the structure of
// the other models' lists and TaiSEIA's fan registers.

#define FAN_SPEEDS12                                                                                          \
    "[['1',1],['2',2],['3',3],['4',4],['5',5],['6',6],['7',7],['8',8],['9',9],['10',10],['11',11],['12',12]]"

static void test_fan(void)
{
    pn_profile_t p;
    // Named commands: 12 speeds, of which the slowest, the fastest and six
    // evenly spaced ones are kept; the one named for oscillation is the
    // oscillation, the operating mode the mode, nanoe by name. A timer is no
    // speed.
    list_profile("[" ERV_POWER ","
                 "{'CommandType':'0x01','CommandName':'運轉模式','ParameterType':'enum','Parameters':[['一般',0],['自然風',1],['睡眠風',2]]},"
                 "{'CommandType':'0x02','CommandName':'風量','ParameterType':'enum','Parameters':" FAN_SPEEDS12 "},"
                 "{'CommandType':'0x05','CommandName':'擺頭','ParameterType':'enum','Parameters':[['關',0],['開',1]]},"
                 "{'CommandType':'0x06','CommandName':'nanoe X','ParameterType':'enum','Parameters':[['關',0],['開',1]]},"
                 "{'CommandType':'0x07','CommandName':'關機定時','ParameterType':'range','Parameters':[['Min',0],['Max',8]]}]",
                 PN_TYPE_FAN, &p);
    CHECK(p.from_list);
    CHECK_INT(p.fan.code, 0x02);
    CHECK_INT(p.fan.auto_value, -1);
    CHECK_INT(p.fan.n, PN_MAX_STEPS);
    static const int kept[] = {1, 3, 4, 6, 7, 9, 10, 12};
    for (int i = 0; i < PN_MAX_STEPS; i++) {
        CHECK_INT(p.fan.steps[i], kept[i]);
    }
    CHECK_INT(p.mode_code, 0x01);
    CHECK_INT(p.mode_n, 3);
    CHECK_STR(p.mode_names[1], "自然風");
    CHECK_INT(p.swing_h.code, 0x05);
    CHECK_INT(p.swing_h.auto_value, 1);
    CHECK_INT(p.swing_h.fixed_value, 0);
    CHECK_INT(p.swing_v.code, PN_NONE);
    CHECK_INT(p.nanoe, 0x06);

    pn_status_t st;
    pn_status_clear(&st);
    pn_status_set(&st, 0x00, 1);
    pn_status_set(&st, 0x01, 1);
    pn_status_set(&st, 0x02, 12);
    pn_status_set(&st, 0x05, 1);
    pn_status_set(&st, 0x06, 1);
    kb_caps_t caps;
    kb_state_t k;
    kb_state_init(&k);
    pn_caps(&p, &st, &caps);
    pn_state(&p, &st, &k);
    CHECK_INT(caps.modes, 3);
    CHECK_STR(caps.mode_names[2], "睡眠風");
    CHECK(caps.fan_control);
    CHECK(!caps.fan_auto);
    CHECK_INT(caps.fan_levels, 5);
    CHECK(caps.swing_h);
    CHECK(!caps.swing_v);
    CHECK(!caps.room_temp);
    CHECK_INT(caps.features, KB_FEAT_NANOE);
    CHECK(k.power);
    CHECK_INT(k.mode, 1);
    CHECK_INT(k.fan, KB_FAN_L5);
    CHECK(k.swing_h);
    CHECK(k.features & KB_FEAT_NANOE);
    CHECK_INT(kb_activity(KB_KIND_FAN, &k), KB_ACT_FAN);
    pn_status_set(&st, 0x05, 0);
    pn_status_set(&st, 0x02, 1);
    pn_state(&p, &st, &k);
    CHECK(!k.swing_h);
    CHECK_INT(k.fan, KB_FAN_L1);

    uint8_t codes[16];
    int n = pn_status_codes(&p, codes, 16);
    CHECK_INT(n, 5);
    CHECK_INT(codes[1], 0x01);
    CHECK_INT(codes[2], 0x02);
    CHECK_INT(codes[3], 0x05);
    CHECK_INT(codes[4], 0x06);

    kb_change_t c;
    pn_write_t w[8];
    kb_change_init(&c);
    c.mask = KB_CHG_MODE | KB_CHG_FAN | KB_CHG_SWING_H | KB_CHG_FEATURES;
    c.mode = 2;
    c.fan = KB_FAN_L5;
    c.swing_h = true;
    c.feature_mask = KB_FEAT_NANOE;
    c.feature_values = 0;
    n = pn_writes(&p, &k, &c, w, 8);
    CHECK_INT(n, 4);
    CHECK_INT(w[0].code, 0x01);
    CHECK_INT(w[0].value, 2);
    CHECK_INT(w[1].code, 0x02);
    CHECK_INT(w[1].value, 12);
    CHECK_INT(w[2].code, 0x05);
    CHECK_INT(w[2].value, 1);
    CHECK_INT(w[3].code, 0x06);
    CHECK_INT(w[3].value, 0);

    // The profile survives the unit document without new keys.
    pn_profile_t q;
    cJSON *j = pn_profile_to_json(&p);
    CHECK(pn_profile_from_json(j, PN_TYPE_FAN, &q));
    CHECK(memcmp(&p, &q, sizeof(p)) == 0);
    cJSON_Delete(j);

    // Names the vocabulary lacks, so TaiSEIA's fan registers: a speed
    // listed as a range at 0x02 (from 0, which would be off), the mode at
    // 0x01 and the oscillation at 0x05 with its values in any order.
    list_profile("[" ERV_POWER ","
                 "{'CommandType':'0x02','CommandName':'x','ParameterType':'range','Parameters':[['Min',0],['Max',5]]},"
                 "{'CommandType':'0x10','CommandName':'w','ParameterType':'range','Parameters':[['Min',0],['Max',9]]},"
                 "{'CommandType':'0x11','CommandName':'v','ParameterType':'enum','Parameters':[['s',0],['t',1]]},"
                 "{'CommandType':'0x05','CommandName':'y','ParameterType':'enum','Parameters':[['ON',1],['OFF',0]]},"
                 "{'CommandType':'0x01','CommandName':'z','ParameterType':'enum','Parameters':[['一般',0],['自然',1]]}]",
                 PN_TYPE_FAN, &p);
    CHECK(p.by_codes);
    CHECK_INT(p.fan.code, 0x02);
    CHECK_INT(p.fan.n, 5);
    CHECK_INT(p.fan.steps[0], 1);
    CHECK_INT(p.fan.steps[4], 5);
    CHECK_STR(p.name_fan, "x");
    CHECK_INT(p.swing_v.code, PN_NONE);
    CHECK_INT(p.swing_h.code, 0x05);
    CHECK_INT(p.swing_h.auto_value, 1);
    CHECK_INT(p.swing_h.fixed_value, 0);
    CHECK_INT(p.mode_code, 0x01);
    CHECK_INT(p.mode_n, 2);
    pn_status_clear(&st);
    pn_status_set(&st, 0x05, 1);
    kb_state_init(&k);
    pn_state(&p, &st, &k);
    CHECK(k.swing_h);
    kb_change_init(&c);
    c.mask = KB_CHG_SWING_H | KB_CHG_FAN;
    c.swing_h = false;
    c.fan = KB_FAN_L2;
    n = pn_writes(&p, &k, &c, w, 8);
    CHECK_INT(n, 2);
    CHECK_INT(w[0].code, 0x02);
    CHECK_INT(w[0].value, 2);
    CHECK_INT(w[1].code, 0x05);
    CHECK_INT(w[1].value, 0);

    // Names first: the range named for the speed, wherever it is, and the
    // oscillation named up and down.
    list_profile("[" ERV_POWER ","
                 "{'CommandType':'0x02','CommandName':'x','ParameterType':'range','Parameters':[['Min',0],['Max',5]]},"
                 "{'CommandType':'0x10','CommandName':'風速','ParameterType':'range','Parameters':[['Min',0],['Max',9]]},"
                 "{'CommandType':'0x11','CommandName':'上下擺頭','ParameterType':'enum','Parameters':[['停止',0],['30度',1]]},"
                 "{'CommandType':'0x05','CommandName':'y','ParameterType':'enum','Parameters':[['ON',1],['OFF',0]]}]",
                 PN_TYPE_FAN, &p);
    CHECK(!p.by_codes);
    CHECK_INT(p.fan.code, 0x10);
    CHECK_INT(p.fan.n, 8);
    CHECK_STR(p.name_fan, "風速");
    CHECK_INT(p.swing_v.code, 0x11);
    CHECK_INT(p.swing_v.auto_value, 1);
    CHECK_INT(p.swing_v.fixed_value, 0);
    CHECK_INT(p.swing_h.code, PN_NONE);

    // A range at 0x02 named or measured in a timer's words is no speed.
    list_profile("[" ERV_POWER ","
                 "{'CommandType':'0x02','CommandName':'x','ParameterType':'range','ParameterUnit':'小時','Parameters':[['Min',0],['Max',8]]}]",
                 PN_TYPE_FAN, &p);
    CHECK_INT(p.fan.code, PN_NONE);
    list_profile("[" ERV_POWER ","
                 "{'CommandType':'0x02','CommandName':'關機定時','ParameterType':'range','Parameters':[['Min',0],['Max',8]]}]",
                 PN_TYPE_FAN, &p);
    CHECK_INT(p.fan.code, PN_NONE);

    // A speed enum at 0x02 goes by its speed names, whatever its order in
    // the list.
    list_profile("[" ERV_POWER ","
                 "{'CommandType':'0x02','CommandName':'段數','ParameterType':'enum','Parameters':[['強',3],['弱',1],['中',2]]},"
                 "{'CommandType':'0x05','CommandName':'左右','ParameterType':'enum','Parameters':[['停',0],['動',1]]}]",
                 PN_TYPE_FAN, &p);
    CHECK_INT(p.fan.code, 0x02);
    CHECK_INT(p.fan.n, 3);
    CHECK_INT(p.fan.steps[0], 1);
    CHECK_INT(p.fan.steps[2], 3);
    CHECK_INT(p.swing_h.code, 0x05);
    CHECK_INT(p.swing_h.auto_value, 1);
    CHECK_INT(p.mode_code, PN_NONE);

    // An earlier purifier: the fan at 0x0E wins over a mode enum at 0x01,
    // nanoe at 0x0D and PM2.5 at 0x53 when 0x07 and 0x50 aren't listed.
    list_profile("[" ERV_POWER ","
                 "{'CommandType':'0x01','CommandName':'m','ParameterType':'enum','Parameters':[['a',0],['b',1],['c',2]]},"
                 "{'CommandType':'0x0E','CommandName':'f','ParameterType':'enum','Parameters':[['x',0],['y',1],['z',2]]},"
                 "{'CommandType':'0x53','CommandName':'p','ParameterType':'','Parameters':[]}]",
                 PN_TYPE_AIR_PURIFIER, &p);
    CHECK_INT(p.fan.code, 0x0E);
    CHECK_INT(p.fan.auto_value, 0);
    CHECK_INT(p.fan.n, 2);
    CHECK_INT(p.nanoe, 0x0D);
    CHECK_INT(p.pm25, 0x53);
    CHECK_STR(p.name_pm25, "p");

    // Nothing at 0x02: no speed. An enum with a single value can't
    // oscillate.
    list_profile("[" ERV_POWER ","
                 "{'CommandType':'0x0c','CommandName':'定時','ParameterType':'range','Parameters':[['Min',1],['Max',8]]},"
                 "{'CommandType':'0x05','CommandName':'擺頭','ParameterType':'enum','Parameters':[['關',0]]}]",
                 PN_TYPE_FAN, &p);
    CHECK_INT(p.fan.code, PN_NONE);
    CHECK_INT(p.swing_h.code, PN_NONE);

    // Without a command list, power only.
    pn_profile_default(PN_TYPE_FAN, &p);
    pn_caps(&p, NULL, &caps);
    CHECK(!caps.fan_control);
    CHECK(!caps.swing_h);
    CHECK_INT(caps.modes, 0);
    CHECK_INT(caps.features, 0);
    n = pn_status_codes(&p, codes, 16);
    CHECK_INT(n, 1);
}

// ---- Vocabulary ----------------------------------------------------------------

static void test_vocabulary(void)
{
    pn_profile_t p;
    const char *list = "[" ERV_POWER ","
                       "{'CommandType':'0x0B','CommandName':'qzvent','ParameterType':'enum',"
                       "'Parameters':[['qzfast',1],['qzauto',5],['qzslow',2]]}]";

    // A wording the vocabulary lacks: the codes decide, and there is no
    // speed at 0x0B.
    list_profile(list, PN_TYPE_FAN, &p);
    CHECK(p.by_codes);
    CHECK_INT(p.fan.code, PN_NONE);
    CHECK(!pn_names("qzvent", PN_W_FAN_SPEED));
    CHECK_INT(pn_speed_rank("qzslow"), -1);

    // The same vocabulary with its words added (by vocab.py from the JSON,
    // see panasonic.mk), and no code changed: the names decide.
    pn_vocab_use(&PN_VOCAB_EXTRA);
    list_profile(list, PN_TYPE_FAN, &p);
    CHECK(!p.by_codes);
    CHECK_INT(p.fan.code, 0x0B);
    CHECK_INT(p.fan.auto_value, 5);
    CHECK_INT(p.fan.n, 2);
    CHECK_INT(p.fan.steps[0], 2);
    CHECK_INT(p.fan.steps[1], 1);
    CHECK_STR(p.name_fan, "qzvent");
    CHECK(pn_names("QZVENT 1", PN_W_FAN_SPEED)); // ASCII letters in any case
    pn_vocab_use(NULL);
    CHECK(!pn_names("qzvent", PN_W_FAN_SPEED));

    // Words match a part of a name, or the whole of it when "exact".
    CHECK(pn_names("運轉風量", PN_W_FAN_SPEED));
    CHECK(pn_names("Off", PN_W_OFF));
    CHECK(!pn_names("Offset", PN_W_OFF));
    CHECK(pn_names("PM2.5", PN_W_PM25));
    CHECK(pn_names("PM2.5 level", PN_W_PM25_LEVEL));
    CHECK(!pn_names("", PN_W_FAN_SPEED));
    CHECK_INT(pn_speed_rank("靜音"), 10);
    CHECK_INT(pn_speed_rank("7"), 7);

    // The GXW model rule turns round a speed enum ordered by its values
    // (names the vocabulary doesn't rank), and only on that model.
    const char *gxw = "[{'CommandType':'0x0E','CommandName':'q','ParameterType':'enum',"
                      "'Parameters':[['a',0],['b',1],['c',2],['d',3]]}]";
    pn_model_acc_t acc;
    for (int model = 0; model < 2; model++) {
        pn_acc_init(&acc);
        cJSON *a = parse_q(gxw);
        const cJSON *it;
        cJSON_ArrayForEach(it, a)
        {
            pn_acc_add(&acc, it);
        }
        cJSON_Delete(a);
        snprintf(acc.model_type, sizeof(acc.model_type), "%s", model ? "GXW" : "OTHER");
        pn_profile_resolve(&acc, PN_TYPE_DEHUMIDIFIER, &p);
        CHECK_INT(p.fan.code, 0x0E);
        CHECK_INT(p.fan.steps[0], model ? 3 : 1);
        CHECK_INT(p.fan.steps[2], model ? 1 : 3);
    }
}

int main(void)
{
    test_strings();
    test_pdu();
    test_ret();
    test_http();
    test_ssdp_xml();
    test_cloud_json();
    test_devlist();
    test_fan_order();
    test_profile_json();
    test_long_ids();
    test_climate();
    test_climate_ranges();
    test_dehumidifier();
    test_purifier();
    test_ventilator();
    test_fan();
    test_vocabulary();
    return check_done();
}
