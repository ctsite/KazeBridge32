// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the WF-RAC integration's pure parts: CRC and base64, the
// airconStat blob both ways, the mapping to kb_core's climate kind, request
// envelopes, replies and the account-management rule. The fixtures under
// fixtures/mhi/ are made by hand in the shape of the module's answers, with
// made-up identifiers.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cJSON.h"
#include "mhi_proto.h"

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/mhi/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
    }
    CHECK(s != NULL);
    return s;
}

static void test_crc_base64(void)
{
    CHECK_INT(mhi_crc16((const uint8_t *)"123456789", 9), 0x29B1);
    CHECK_INT(mhi_crc16(NULL, 0), 0xFFFF);

    char out[16];
    CHECK_INT(mhi_b64_encode((const uint8_t *)"Man", 3, out, sizeof(out)), 4);
    CHECK_STR(out, "TWFu");
    CHECK_INT(mhi_b64_encode((const uint8_t *)"Ma", 2, out, sizeof(out)), 4);
    CHECK_STR(out, "TWE=");
    CHECK_INT(mhi_b64_encode((const uint8_t *)"M", 1, out, sizeof(out)), 4);
    CHECK_STR(out, "TQ==");
    CHECK_INT(mhi_b64_encode((const uint8_t *)"Man", 3, out, 4), 0); // no room for the NUL

    uint8_t buf[8];
    CHECK_INT(mhi_b64_decode("TWFu", buf, sizeof(buf)), 3);
    CHECK(memcmp(buf, "Man", 3) == 0);
    CHECK_INT(mhi_b64_decode("TQ==", buf, sizeof(buf)), 1);
    CHECK_INT(buf[0], 'M');
    CHECK_INT(mhi_b64_decode("TW!u", buf, sizeof(buf)), -1);
    CHECK_INT(mhi_b64_decode("TWFuTWFuTWFu", buf, sizeof(buf)), -1); // too long for buf

    // Round trip over every byte value.
    uint8_t all[256], back[256];
    for (int i = 0; i < 256; i++) {
        all[i] = (uint8_t)i;
    }
    char enc[400];
    CHECK(mhi_b64_encode(all, sizeof(all), enc, sizeof(enc)) > 0);
    CHECK_INT(mhi_b64_decode(enc, back, sizeof(back)), 256);
    CHECK(memcmp(all, back, 256) == 0);
}

static void test_tables(void)
{
    // (raw - 59) / 4 over the living range, the table's ends elsewhere.
    CHECK_INT(MHI_INDOOR_TENTHS[167], 270);
    CHECK_INT(MHI_INDOOR_TENTHS[0], -300);
    CHECK_INT(MHI_INDOOR_TENTHS[255], 520);
    CHECK_INT(MHI_OUTDOOR_TENTHS[0], -500);
    CHECK_INT(MHI_OUTDOOR_TENTHS[255], 430);
    CHECK_INT(MHI_OUTDOOR_TENTHS[120], 77);
}

static void read_stat(const char *name, mhi_reply_t *r, mhi_statinfo_t *si, mhi_stat_t *st)
{
    char *s = fixture(name);
    CHECK(mhi_reply_parse(s, r));
    free(s);
    CHECK(mhi_statinfo_read(r->contents, si));
    CHECK(mhi_stat_decode(si->stat, st));
}

static void test_decode_extended(void)
{
    mhi_reply_t r;
    mhi_statinfo_t si;
    mhi_stat_t st;
    read_stat("get_aircon_stat.json", &r, &si, &st);
    CHECK_INT(r.result, 0);
    CHECK_STR(si.firm_type, "WF-RAC-HTTPS");
    CHECK_STR(si.wireless, "025");
    CHECK_STR(si.mcu, "200");
    CHECK_INT(si.expires, 1766199000);
    CHECK_INT(si.accounts, 2);

    CHECK(st.power);
    CHECK(st.mode_known);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_FLOAT(st.setpoint, 26.5);
    CHECK(st.fan_known);
    CHECK_INT(st.fan, KB_FAN_LEVEL(2));
    CHECK(!st.swing_v);
    CHECK_INT(st.ud_pos, 2);
    CHECK(st.lr_reported);
    CHECK(!st.swing_h);
    CHECK_INT(st.lr_pos, 3);
    CHECK(!st.entrust);
    CHECK(st.compressor);
    CHECK(!st.defrost);
    CHECK_INT(st.model, 1);
    CHECK_INT(st.error, 0);
    CHECK(st.room_from_segment);
    CHECK_FLOAT(st.room_temp, 27.0);
    CHECK_FLOAT(st.outdoor_temp, 7.7);
    CHECK_FLOAT(st.energy_kwh, 2.5);
    CHECK(!mhi_account_v2(st.model, si.wireless, si.mcu));

    kb_state_t ks;
    kb_caps_t kc;
    kb_state_init(&ks);
    mhi_stat_to_kb(&st, st.lr_reported, &ks, &kc);
    CHECK(ks.power);
    CHECK_INT(ks.mode, KB_MODE_COOL);
    CHECK_FLOAT(ks.setpoint[KB_MODE_COOL], 26.5);
    CHECK_FLOAT(ks.setpoint[KB_MODE_HEAT], 26.5);
    CHECK_FLOAT(ks.setpoint[KB_MODE_FAN], NAN);
    CHECK_INT(ks.fan, KB_FAN_LEVEL(2));
    CHECK(!ks.swing_v);
    CHECK(!ks.swing_h);
    CHECK_FLOAT(ks.room_temp, 27.0);
    CHECK_FLOAT(ks.outdoor_temp, 7.7);
    CHECK_INT(ks.compressor, KB_COMPRESSOR_RUNNING);
    CHECK_INT(kc.modes, 0x1F);
    CHECK_FLOAT(kc.setpoint_min, 18);
    CHECK_FLOAT(kc.setpoint_max, 30);
    CHECK_FLOAT(kc.setpoint_step, 0.5);
    CHECK(kc.fan_control && kc.fan_auto && !kc.fan_quiet);
    CHECK_INT(kc.fan_levels, 4);
    CHECK(kc.swing_v && kc.swing_h);
    CHECK(kc.room_temp && kc.outdoor_temp);
    mhi_reply_free(&r);
}

static void test_decode_legacy(void)
{
    mhi_reply_t r;
    mhi_statinfo_t si;
    mhi_stat_t st;
    read_stat("get_aircon_stat_legacy.json", &r, &si, &st);
    CHECK_INT(r.result, 0); // given as a string
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_FLOAT(st.setpoint, 22);
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK(st.swing_v);
    CHECK(!st.lr_reported); // byte 12 is the legacy constant 1
    CHECK_INT(st.model, 0);
    char label[8];
    mhi_error_label(st.error, label);
    CHECK_STR(label, "M05");
    CHECK_FLOAT(st.room_temp, 23.0);
    CHECK_FLOAT(st.outdoor_temp, NAN);
    CHECK_FLOAT(st.energy_kwh, NAN);
    // MCU 142 is account management V2.
    CHECK(mhi_account_v2(st.model, si.wireless, si.mcu));

    kb_state_t ks;
    kb_caps_t kc;
    kb_state_init(&ks);
    ks.outdoor_temp = 5; // the last known value stays
    mhi_stat_to_kb(&st, false, &ks, &kc);
    CHECK(!ks.power);
    CHECK_INT(ks.mode, KB_MODE_HEAT);
    CHECK(ks.swing_v);
    CHECK(!kc.swing_h);
    CHECK(!kc.outdoor_temp);
    CHECK_FLOAT(ks.outdoor_temp, 5);
    CHECK_INT(ks.compressor, KB_COMPRESSOR_STOPPED);
    mhi_reply_free(&r);
}

static void test_decode_bad(void)
{
    mhi_stat_t st;
    uint8_t short_blob[20] = {0};
    CHECK(!mhi_stat_parse(short_blob, sizeof(short_blob), &st));
    CHECK(!mhi_stat_decode("!!!", &st));
    // A COMMAND segment count that points past the end.
    uint8_t blob[60] = {0};
    blob[18] = 9;
    CHECK(!mhi_stat_parse(blob, sizeof(blob), &st));
    // Unknown mode and fan bits: not known, so the last values stay.
    blob[18] = 1;
    blob[25 + 2] = 0x3C | 0x01;
    blob[25 + 3] = 0x05;
    CHECK(mhi_stat_parse(blob, sizeof(blob), &st));
    CHECK(!st.mode_known);
    CHECK(!st.fan_known);
    kb_state_t ks;
    kb_caps_t kc;
    kb_state_init(&ks);
    ks.mode = KB_MODE_DRY;
    ks.fan = KB_FAN_LEVEL(3);
    mhi_stat_to_kb(&st, false, &ks, &kc);
    CHECK_INT(ks.mode, KB_MODE_DRY);
    CHECK_INT(ks.fan, KB_FAN_LEVEL(3));

    char label[8];
    mhi_error_label(0, label);
    CHECK_STR(label, "00");
    mhi_error_label(0x80, label);
    CHECK_STR(label, "M00");
    mhi_error_label(36, label);
    CHECK_STR(label, "E36");
}

// Decode a command blob back into its two blocks and check both CRCs.
static void split_blob(const char *b64, uint8_t cmd[18], uint8_t rcv[18])
{
    uint8_t blob[64];
    int n = mhi_b64_decode(b64, blob, sizeof(blob));
    CHECK_INT(n, 50);
    if (n != 50) {
        memset(cmd, 0, 18);
        memset(rcv, 0, 18);
        return;
    }
    static const uint8_t trailer[5] = {1, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(memcmp(blob + 18, trailer, 5) == 0);
    CHECK(memcmp(blob + 25 + 18, trailer, 5) == 0);
    uint16_t c1 = mhi_crc16(blob, 23), c2 = mhi_crc16(blob + 25, 23);
    CHECK_INT(blob[23] | blob[24] << 8, c1);
    CHECK_INT(blob[48] | blob[49] << 8, c2);
    memcpy(cmd, blob, 18);
    memcpy(rcv, blob + 25, 18);
    // The blob decodes as a state too: the RECEIVE half is the new state.
    mhi_stat_t back;
    CHECK(mhi_stat_parse(blob, 50, &back));
}

static void base_stat(mhi_stat_t *st)
{
    mhi_reply_t r;
    mhi_statinfo_t si;
    read_stat("get_aircon_stat.json", &r, &si, st);
    mhi_reply_free(&r);
}

static void test_command_setpoint(void)
{
    mhi_stat_t cur, after;
    base_stat(&cur);
    kb_change_t chg;
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 22.0f;
    char b64[MHI_BLOB_B64_LEN];
    int n = mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after);
    CHECK(n > 0);
    uint8_t c[18], r[18];
    split_blob(b64, c, r);
    // Only the setpoint's value and set-bit; the room sensor byte is 0xFF.
    static const uint8_t want[18] = {0, 0, 0, 0, 44 | 0x80, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(memcmp(c, want, 18) == 0);
    // RECEIVE: model 1, on + cool, fan level 2 at position 2, 22 °C, left/right position 3.
    CHECK_INT(r[0], 1);
    CHECK_INT(r[2], 0x01 | 0x08);
    CHECK_INT(r[3], 0x01 | 0x20);
    CHECK_INT(r[4], 44);
    CHECK_INT(r[5], 0xFF);
    CHECK_INT(r[11], 3);
    CHECK_INT(r[12], 0x80); // model 1 carries the self-clean bits
    CHECK_FLOAT(after.setpoint, 22);

    // Rounded to half a degree and kept in 18..30.
    chg.setpoint = 31.2f;
    CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
    split_blob(b64, c, r);
    CHECK_INT(c[4], 60 | 0x80);
    chg.setpoint = 20.2f;
    CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
    split_blob(b64, c, r);
    CHECK_INT(c[4], 40 | 0x80);

    // A setpoint for another mode than the one the unit is in: nothing to send.
    chg.setpoint_mode = KB_MODE_HEAT;
    CHECK_INT(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after), 0);
    // Too small an output buffer.
    chg.setpoint_mode = -1;
    CHECK_INT(mhi_command_build(&cur, &chg, 1, 3, true, b64, 20, &after), -1);
}

static void test_command_power_mode_fan(void)
{
    mhi_stat_t cur, after;
    base_stat(&cur);
    kb_change_t chg;
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_FAN;
    chg.power = true;
    chg.mode = KB_MODE_HEAT;
    chg.fan = KB_FAN_AUTO;
    char b64[MHI_BLOB_B64_LEN];
    CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
    uint8_t c[18], r[18];
    split_blob(b64, c, r);
    CHECK_INT(c[2], 0x03 | 0x30); // power on + set-bit, heat (0x10) + set-bit
    CHECK_INT(c[3], 0x0F);        // auto (0x07) + set-bit
    CHECK_INT(c[4], 0);
    CHECK_INT(r[2], 0x01 | 0x10);
    CHECK_INT(r[3] & 0x0F, 0x07);

    // Each mode's command bits, and off.
    static const struct {
        uint8_t mode, bits;
    } modes[] = {{KB_MODE_AUTO, 0x20}, {KB_MODE_COOL, 0x28}, {KB_MODE_HEAT, 0x30}, {KB_MODE_FAN, 0x2C},
                 {KB_MODE_DRY, 0x24}};
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        kb_change_init(&chg);
        chg.mask = KB_CHG_MODE;
        chg.mode = modes[i].mode;
        CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
        split_blob(b64, c, r);
        CHECK_INT(c[2], modes[i].bits);
        CHECK_INT(after.mode, modes[i].mode);
    }
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER;
    chg.power = false;
    CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
    split_blob(b64, c, r);
    CHECK_INT(c[2], 0x02);
    CHECK_INT(r[2] & 0x03, 0);

    // Fan levels: 1..4 as 8, 9, 10, 14; quiet and level 5 fold into the ends.
    static const uint8_t fan_cmd[] = {0x0F, 0x08, 0x08, 0x09, 0x0A, 0x0E, 0x0E};
    for (uint8_t f = KB_FAN_AUTO; f <= KB_FAN_L5; f++) {
        kb_change_init(&chg);
        chg.mask = KB_CHG_FAN;
        chg.fan = f;
        CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
        split_blob(b64, c, r);
        CHECK_INT(c[3], fan_cmd[f]);
    }

    // A setpoint with a change to fan mode is dropped.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_SETPOINT;
    chg.mode = KB_MODE_FAN;
    chg.setpoint = 24;
    CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
    split_blob(b64, c, r);
    CHECK_INT(c[4], 0);

    // A change of nothing this unit has.
    kb_change_init(&chg);
    chg.mask = KB_CHG_FEATURES | KB_CHG_TARGET_HUMIDITY;
    CHECK_INT(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after), 0);
}

static void test_command_swing(void)
{
    mhi_stat_t cur, after;
    base_stat(&cur);
    kb_change_t chg;
    char b64[MHI_BLOB_B64_LEN];
    uint8_t c[18], r[18];

    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_V;
    chg.swing_v = true;
    CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
    split_blob(b64, c, r);
    CHECK_INT(c[2], 0xC0);
    CHECK_INT(c[3], 0x80);
    CHECK_INT(r[2] & 0x40, 0x40);

    chg.swing_v = false;
    CHECK(mhi_command_build(&cur, &chg, 2, 3, true, b64, sizeof(b64), &after) > 0);
    split_blob(b64, c, r);
    CHECK_INT(c[2], 0x80);
    CHECK_INT(c[3], 0x80 | 0x20);
    CHECK_INT(after.ud_pos, 2);

    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_H;
    chg.swing_h = true;
    CHECK(mhi_command_build(&cur, &chg, 1, 3, true, b64, sizeof(b64), &after) > 0);
    split_blob(b64, c, r);
    CHECK_INT(c[12], 0x03);
    CHECK_INT(c[11], 0x10);
    CHECK_INT(r[12] & 0x03, 0x01);

    chg.swing_h = false;
    CHECK(mhi_command_build(&cur, &chg, 1, 5, true, b64, sizeof(b64), &after) > 0);
    split_blob(b64, c, r);
    CHECK_INT(c[12], 0x02);
    CHECK_INT(c[11], 0x15);

    // A unit that never reported its left/right vanes gets no such command.
    CHECK_INT(mhi_command_build(&cur, &chg, 1, 5, false, b64, sizeof(b64), &after), 0);
}

static void test_requests(void)
{
    char op[MHI_UUID_LEN], dev[MHI_UUID_LEN], op2[MHI_UUID_LEN];
    mhi_operator_id("246f28aabbcc", op);
    mhi_operator_id("246F28AABBCC", op2);
    CHECK_INT(strlen(op), 36);
    CHECK_STR(op, op2); // case doesn't matter
    CHECK(op[8] == '-' && op[13] == '-' && op[18] == '-' && op[23] == '-');
    CHECK(op[14] == '4');
    CHECK(strchr("89ab", op[19]) != NULL);
    CHECK(strstr(op, "246f28aabbcc") == NULL); // not the MAC itself
    mhi_operator_id("246f28aabbcd", op2);
    CHECK(strcmp(op, op2) != 0);
    mhi_device_id("246f28aabbcc", dev);
    CHECK(strlen(dev) <= 36);
    CHECK(strncmp(dev, "KazeBridge32-", 13) == 0);

    char *s = mhi_request("getAirconStat", "1.0", dev, op, 1766200000, mhi_contents_aircon("0a1b2c3d4e5f"), false);
    cJSON *o = cJSON_Parse(s);
    CHECK_STR(cJSON_GetObjectItem(o, "apiVer")->valuestring, "1.0");
    CHECK_STR(cJSON_GetObjectItem(o, "command")->valuestring, "getAirconStat");
    CHECK_STR(cJSON_GetObjectItem(o, "deviceId")->valuestring, dev);
    CHECK_STR(cJSON_GetObjectItem(o, "operatorId")->valuestring, op);
    CHECK_INT((long long)cJSON_GetObjectItem(o, "timestamp")->valuedouble, 1766200000);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "contents"), "airconId")->valuestring, "0a1b2c3d4e5f");
    CHECK(cJSON_GetObjectItem(o, "opemode") == NULL);
    cJSON_Delete(o);
    free(s);

    s = mhi_request("getDeviceInfo", "1.0", dev, op, 1766200000, NULL, false);
    o = cJSON_Parse(s);
    CHECK(cJSON_GetObjectItem(o, "contents") == NULL);
    cJSON_Delete(o);
    free(s);

    // V2: apiVer 2.0, the unit's MAC as operator and account, opemode 0.
    s = mhi_request("setAirconStat", "2.0", dev, "0a1b2c3d4e5f", 1766200000,
                    mhi_contents_set("0a1b2c3d4e5f", "AAAA"), true);
    o = cJSON_Parse(s);
    CHECK_STR(cJSON_GetObjectItem(o, "apiVer")->valuestring, "2.0");
    CHECK_INT(cJSON_GetObjectItem(o, "opemode")->valueint, 0);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "contents"), "airconStat")->valuestring, "AAAA");
    cJSON_Delete(o);
    free(s);

    s = mhi_request("updateAccountInfo", "1.0", dev, op, 1766200000,
                    mhi_contents_account(op, "0a1b2c3d4e5f", "UTC"), false);
    o = cJSON_Parse(s);
    cJSON *c = cJSON_GetObjectItem(o, "contents");
    CHECK_STR(cJSON_GetObjectItem(c, "accountId")->valuestring, op);
    CHECK_INT(cJSON_GetObjectItem(c, "remote")->valueint, 0);
    CHECK_STR(cJSON_GetObjectItem(c, "timezone")->valuestring, "UTC");
    cJSON_Delete(o);
    free(s);
}

static void test_replies(void)
{
    char *s = fixture("get_device_info.json");
    mhi_reply_t r;
    CHECK(mhi_reply_parse(s, &r));
    free(s);
    mhi_devinfo_t di;
    CHECK(mhi_devinfo_read(r.contents, &di));
    CHECK_STR(di.aircon_id, "0a1b2c3d4e5f");
    CHECK_STR(di.mac, "0a1b2c3d4e5f");
    mhi_reply_free(&r);

    s = fixture("set_refused.json");
    CHECK(mhi_reply_parse(s, &r));
    free(s);
    CHECK_INT(r.result, 12);
    CHECK(mhi_result_write_refused(r.result));
    mhi_statinfo_t si;
    CHECK(mhi_statinfo_read(r.contents, &si));
    CHECK_INT(si.expires, 1766200042);
    CHECK_STR(si.wireless, "");
    CHECK_INT(si.accounts, -1);
    mhi_reply_free(&r);

    CHECK(!mhi_reply_parse("not json", &r));
    CHECK(!mhi_reply_parse("[1]", &r));
    CHECK(!mhi_reply_parse(NULL, &r));
    CHECK(mhi_reply_parse("{\"command\":\"getAirconStat\"}", &r));
    CHECK_INT(r.result, -1);
    CHECK(r.contents == NULL);
    CHECK(!mhi_statinfo_read(r.contents, &si));
    mhi_reply_free(&r);

    CHECK_STR(mhi_result_text("getAirconStat", 1), "no fresh data from the indoor unit");
    CHECK(strstr(mhi_result_text("updateAccountInfo", 2), "four account slots") != NULL);
    CHECK(strstr(mhi_result_text("setAirconStat", 12), "write lock") != NULL);
    CHECK(!mhi_result_write_refused(2));
}

static void test_ids_and_accounts(void)
{
    char id[40];
    CHECK(mhi_local_id("1A2B3C4D5E6F", id, sizeof(id)));
    CHECK_STR(id, "1a2b3c4d5e6f");
    CHECK(!mhi_local_id("", id, sizeof(id)));
    CHECK(!mhi_local_id("aa:bb", id, sizeof(id)));
    CHECK(!mhi_local_id("0123456789012345678901234567890123", id, sizeof(id)));
    CHECK(!mhi_local_id("abcdef", id, 4));

    CHECK(!mhi_account_v2(0, "025", "200"));
    CHECK(mhi_account_v2(0, "033", "222"));
    CHECK(mhi_account_v2(1, "010", "142"));
    CHECK(!mhi_account_v2(1, "010", "131"));
    CHECK(!mhi_account_v2(2, "054", "999"));
    CHECK(mhi_account_v2(2, "054", "199"));
    CHECK(!mhi_account_v2(2, "054", "200"));
    CHECK(mhi_account_v2(2, "054", "299"));
    CHECK(!mhi_account_v2(2, "054", "300"));
    // ZT units go by the wireless version.
    CHECK(mhi_account_v2(3, "054", "999"));
    CHECK(!mhi_account_v2(3, "029", "142"));
    CHECK(!mhi_account_v2(1, "", ""));
    CHECK(!mhi_account_v2(1, "010", "unknown"));
    CHECK(!mhi_account_v2(1, NULL, NULL));
}

int main(void)
{
    test_crc_base64();
    test_tables();
    test_decode_extended();
    test_decode_legacy();
    test_decode_bad();
    test_command_setpoint();
    test_command_power_mode_fan();
    test_command_swing();
    test_requests();
    test_replies();
    test_ids_and_accounts();
    return check_done();
}
