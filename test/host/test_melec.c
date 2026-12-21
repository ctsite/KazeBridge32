// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Mitsubishi Electric integration's local interface: the
// /smart envelope against replies encrypted by another implementation, the
// status reply and its bus frames, the mapping to kb_core's climate kind,
// and settings commands. The fixtures under fixtures/melec/ hold made-up
// values and fake identifiers.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "mbedtls/aes.h"
#include "mbedtls/base64.h"
#include "melec_crypt.h"
#include "melec_proto.h"

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/melec/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
    }
    CHECK(s != NULL);
    return s;
}

static bool status_of(const char *name, melec_status_t *st)
{
    char *xml = fixture(name);
    bool ok = xml && melec_status_parse(xml, st);
    free(xml);
    return ok;
}

static const uint8_t IV[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static void test_envelope(void)
{
    // The status request, as another implementation encrypts it.
    char *want = fixture("request.esv");
    char *body = melec_wrap(MELEC_STATUS_REQUEST, MELEC_DEFAULT_KEY, IV);
    CHECK_STR(body, want);
    char *back = melec_unwrap(body, MELEC_DEFAULT_KEY);
    CHECK_STR(back, MELEC_STATUS_REQUEST);
    free(want);
    free(body);
    free(back);

    // A reply encrypted by another implementation.
    char *esv = fixture("status.esv");
    char *xml = fixture("status.xml");
    char *plain = melec_unwrap(esv, MELEC_DEFAULT_KEY);
    CHECK_STR(plain, xml);
    free(plain);

    // A plaintext that fills its blocks exactly still gets a padding block.
    const char *exact = "<CSV>0123456789</CSV>abcdefghijk"; // 32 bytes
    CHECK_INT((int)strlen(exact), 32);
    body = melec_wrap(exact, MELEC_DEFAULT_KEY, IV);
    back = melec_unwrap(body, MELEC_DEFAULT_KEY);
    CHECK_STR(back, exact);
    free(body);
    free(back);

    // Stray bytes after </LSV>, a NUL among them, before the padding.
    {
        size_t n = strlen(xml), padded = (n + 3 + 1 + 15) / 16 * 16;
        uint8_t *plainb = calloc(1, padded), *raw = malloc(16 + padded);
        memcpy(plainb, xml, n);
        memcpy(plainb + n, "\x01\x00\x7f", 3);
        plainb[n + 3] = 0x80;
        memcpy(raw, IV, 16);
        uint8_t chain[16];
        memcpy(chain, IV, 16);
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        mbedtls_aes_setkey_enc(&aes, MELEC_DEFAULT_KEY, 128);
        mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, padded, chain, plainb, raw + 16);
        mbedtls_aes_free(&aes);
        size_t cap = (16 + padded + 2) / 3 * 4 + 32, len = 0;
        char *env = malloc(cap);
        strcpy(env, "<ESV>");
        mbedtls_base64_encode((unsigned char *)env + 5, cap - 12, &len, raw, 16 + padded);
        strcpy(env + 5 + len, "</ESV>");
        plain = melec_unwrap(env, MELEC_DEFAULT_KEY);
        CHECK_STR(plain, xml);
        free(plain);
        free(env);
        free(raw);
        free(plainb);
    }

    // Another key, or no envelope: nothing.
    uint8_t other[MELEC_KEY_LEN];
    memcpy(other, MELEC_DEFAULT_KEY, sizeof(other));
    other[0] ^= 1;
    CHECK(melec_unwrap(esv, other) == NULL);
    CHECK(melec_unwrap("<html>no</html>", MELEC_DEFAULT_KEY) == NULL);
    CHECK(melec_unwrap("<ESV>!!!</ESV>", MELEC_DEFAULT_KEY) == NULL);
    CHECK(melec_unwrap("<ESV>AAECAwQFBgcICQoLDA0ODw==</ESV>", MELEC_DEFAULT_KEY) == NULL); // an IV alone
    CHECK(melec_unwrap(NULL, MELEC_DEFAULT_KEY) == NULL);
    free(esv);
    free(xml);
}

static void test_status(void)
{
    melec_status_t st;
    kb_state_t state;
    kb_caps_t caps;

    CHECK(status_of("status.xml", &st));
    CHECK_STR(st.mac, "020000000001");
    CHECK_STR(st.serial, "1000000001");
    CHECK_STR(st.app_ver, "99.00");
    CHECK_INT(st.rssi, -50);
    CHECK(st.caps_known && st.heat && st.dry && st.fan_mode && st.fan_auto);
    CHECK(st.has_vane && st.has_swing && st.outdoor_sensor && st.ext_range);
    CHECK_INT(st.fan_speeds, 5);
    CHECK_FLOAT(st.cool_min, 16);
    CHECK_FLOAT(st.heat_min, 10);
    CHECK_FLOAT(st.heat_max, 31);
    CHECK(st.have_settings && st.power);
    CHECK_INT(st.mode_raw, 0x0b);
    CHECK_FLOAT(st.setpoint, 22.5);
    CHECK(st.fine_setpoint);
    CHECK_INT(st.fan_raw, 0);
    CHECK_INT(st.vane_v, 1);
    CHECK_INT(st.vane_h, 5);
    CHECK_FLOAT(st.room, 22);
    CHECK_FLOAT(st.outdoor, 20);
    CHECK(st.have_error);
    CHECK_INT(st.error_code, 0x8000);
    CHECK(st.have_op && st.operating);
    CHECK_INT(st.power_w, 171);
    CHECK_INT(st.energy_100wh, 8712);
    CHECK(st.have_run);
    CHECK_INT(st.bad_frames, 1); // a frame with a wrong checksum is skipped

    kb_state_init(&state);
    kb_caps_init(&caps);
    melec_to_kb(&st, true, &state, &caps);
    CHECK_INT(caps.modes, 0x1F);
    CHECK_FLOAT(caps.setpoint_min, 10);
    CHECK_FLOAT(caps.setpoint_max, 31);
    CHECK_FLOAT(caps.setpoint_step, 0.5);
    CHECK(caps.fan_control && caps.fan_auto && caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 4);
    CHECK(caps.swing_v && caps.swing_h && caps.room_temp && caps.outdoor_temp);
    CHECK(state.power);
    CHECK_INT(state.mode, KB_MODE_COOL); // with i-See on
    CHECK_FLOAT(state.setpoint[KB_MODE_COOL], 22.5);
    CHECK_FLOAT(state.setpoint[KB_MODE_HEAT], 22.5);
    CHECK(isnan(state.setpoint[KB_MODE_FAN]));
    CHECK_INT(state.fan, KB_FAN_AUTO);
    CHECK(!state.swing_v && !state.swing_h);
    CHECK_FLOAT(state.room_temp, 22);
    CHECK_FLOAT(state.outdoor_temp, 20);
    CHECK_INT(state.compressor, KB_COMPRESSOR_RUNNING);
    CHECK_FLOAT(state.power_w, 171);

    // Three speeds, no vane, the legacy setpoint only, an error, off outdoors.
    CHECK(status_of("status_3speed.xml", &st));
    CHECK_STR(st.mac, "020000000002");
    CHECK_INT(st.fan_speeds, 3);
    CHECK(!st.has_vane && !st.has_swing);
    CHECK_FLOAT(st.setpoint, 21);
    CHECK(!st.fine_setpoint);
    CHECK_INT(st.error_code, 0x1234);
    CHECK(isnan(st.outdoor));
    CHECK_FLOAT(st.room, 21); // the coarse reading
    kb_state_init(&state);
    kb_caps_init(&caps);
    melec_to_kb(&st, false, &state, &caps);
    CHECK_INT(state.mode, KB_MODE_HEAT);
    CHECK_FLOAT(caps.setpoint_min, 10);
    CHECK_FLOAT(caps.setpoint_max, 30);
    CHECK_FLOAT(caps.setpoint_step, 1);
    CHECK(!caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 3);
    CHECK_INT(state.fan, KB_FAN_LEVEL(3)); // raw 5, the top of three
    CHECK(!caps.swing_v && !caps.swing_h);
    CHECK(caps.outdoor_temp);
    CHECK(isnan(state.outdoor_temp));
    CHECK_INT(state.compressor, KB_COMPRESSOR_UNKNOWN);

    // No capabilities: every mode, 16..31, five speeds; auto while cooling.
    CHECK(status_of("status_nocaps.xml", &st));
    CHECK(!st.caps_known);
    kb_state_init(&state);
    kb_caps_init(&caps);
    melec_to_kb(&st, true, &state, &caps);
    CHECK_INT(caps.modes, 0x1F);
    CHECK_FLOAT(caps.setpoint_min, 16);
    CHECK_FLOAT(caps.setpoint_max, 31);
    CHECK(caps.swing_v && caps.fan_quiet);
    CHECK_INT(state.mode, KB_MODE_AUTO);
    CHECK_INT(state.fan, KB_FAN_QUIET);
    CHECK(state.swing_v && state.swing_h);
    CHECK_FLOAT(state.setpoint[KB_MODE_AUTO], 24);
    CHECK(!caps.room_temp);

    // Not an interface's reply.
    CHECK(!melec_status_parse("<html></html>", &st));
    CHECK(!melec_status_parse("<LSV><SERIAL>1</SERIAL></LSV>", &st));
    CHECK(!melec_status_parse("<LSV><MAC>zz:zz</MAC></LSV>", &st));
    CHECK(!melec_status_parse(NULL, &st));

    CHECK_INT(melec_mode_from_raw(8), KB_MODE_AUTO);
    CHECK_INT(melec_mode_from_raw(0), KB_MODE_AUTO);
    CHECK_INT(melec_mode_from_raw(0x19), KB_MODE_AUTO);
    CHECK_INT(melec_mode_from_raw(0x23), KB_MODE_AUTO);
    CHECK_INT(melec_mode_from_raw(1), KB_MODE_HEAT);
    CHECK_INT(melec_mode_from_raw(9), KB_MODE_HEAT);
    CHECK_INT(melec_mode_from_raw(10), KB_MODE_DRY);
    CHECK_INT(melec_mode_from_raw(3), KB_MODE_COOL);
    CHECK_INT(melec_mode_from_raw(7), KB_MODE_FAN);
}

// The frame inside a command's plaintext; false when there is none or its
// checksum is wrong.
static bool frame_of(const char *plain, uint8_t f[MELEC_FRAME_LEN])
{
    const char *v = strstr(plain, "<VALUE>");
    if (!v || strncmp(plain, "<CSV><CODE>", 11) || !strstr(plain, "</VALUE></CODE></CSV>")) {
        return false;
    }
    v += 7;
    for (int i = 0; i < MELEC_FRAME_LEN; i++) {
        unsigned b;
        if (sscanf(v + 2 * i, "%2x", &b) != 1) {
            return false;
        }
        f[i] = (uint8_t)b;
    }
    return f[0] == 0xFC && f[1] == 0x41 && f[5] == 0x01 && f[20] == 0x41 && f[21] == melec_checksum(f);
}

static melec_status_t s_after;
static uint16_t s_done;

static bool cmd(const melec_status_t *st, const kb_change_t *chg, uint8_t fixed, uint8_t f[MELEC_FRAME_LEN])
{
    char out[128];
    s_done = melec_command(st, chg, fixed, 3, out, sizeof(out), &s_after);
    if (!s_done) {
        return false;
    }
    bool ok = frame_of(out, f);
    CHECK(ok);
    return ok;
}

static void hex_of(const uint8_t f[MELEC_FRAME_LEN], char out[MELEC_FRAME_LEN * 2 + 1])
{
    for (int i = 0; i < MELEC_FRAME_LEN; i++) {
        snprintf(out + 2 * i, 3, "%02x", f[i]);
    }
}

// Whole frames as another implementation's tests fix them, from its
// starting state: off, mode byte 0, 22 °C on both scales, the rest 0.
static void test_frames(void)
{
    melec_status_t st;
    memset(&st, 0, sizeof(st));
    st.have_settings = true;
    st.setpoint = 22;
    st.fine_setpoint = true;
    st.room = st.outdoor = NAN;
    kb_change_t chg;
    uint8_t f[MELEC_FRAME_LEN];
    char hex[MELEC_FRAME_LEN * 2 + 1];
    char out[128];

    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER;
    chg.power = true;
    CHECK(cmd(&st, &chg, 0, f));
    hex_of(f, hex);
    CHECK_STR(hex, "fc410130100101020100090000000000000000ac4183");
    CHECK(melec_command(&st, &chg, 0, 0, out, sizeof(out), &s_after));
    CHECK_STR(out, "<CSV><CODE><VALUE>fc410130100101020100090000000000000000ac4183</VALUE></CODE></CSV>");

    static const struct {
        uint8_t mode;
        const char *hex;
    } modes[] = {
        {KB_MODE_AUTO, "fc410130100102020008090000000000000000ac417b"},
        {KB_MODE_FAN, "fc410130100102020007090000000000000000ac417c"},
        {KB_MODE_COOL, "fc410130100102020003090000000000000000ac4180"},
        {KB_MODE_HEAT, "fc410130100102020001090000000000000000ac4182"},
    };
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        kb_change_init(&chg);
        chg.mask = KB_CHG_MODE;
        chg.mode = modes[i].mode;
        CHECK(cmd(&st, &chg, 0, f));
        hex_of(f, hex);
        CHECK_STR(hex, modes[i].hex);
    }

    // The fan flag, from on, fan mode, 24 °C, both vanes at 1: the lowest
    // speed, which a unit of five speeds offers as quiet.
    st.power = true;
    st.mode_raw = 7;
    st.setpoint = 24;
    st.fan_raw = 3;
    st.vane_v = 1;
    st.vane_h = 1;
    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN;
    chg.fan = KB_FAN_QUIET;
    CHECK(cmd(&st, &chg, 0, f));
    hex_of(f, hex);
    CHECK_STR(hex, "fc410130100108020107070101000000000001b04170");
}

// A reply missing groups keeps the last values; capabilities stay.
static void test_merge(void)
{
    melec_status_t last, fresh;
    CHECK(status_of("status.xml", &last));
    CHECK(status_of("status_nocaps.xml", &fresh)); // settings only, another MAC
    melec_status_merge(&last, &fresh);
    CHECK_STR(last.mac, "020000000003");
    CHECK_STR(last.serial, "1000000003");
    CHECK(last.caps_known);
    CHECK_INT(last.fan_speeds, 5);
    CHECK_INT(last.mode_raw, 0x1b);
    CHECK(last.have_op);
    CHECK_INT(last.energy_100wh, 8712); // no 0x06 in the reply: kept
    CHECK_FLOAT(last.room, 22);
    CHECK_INT(last.bad_frames, 0);
}

static void test_overlay(void)
{
    melec_status_t st, sent, shown;
    CHECK(status_of("status.xml", &st)); // on, cool, 22.5, fan auto
    kb_change_t chg;
    uint8_t f[MELEC_FRAME_LEN];
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN;
    chg.mode = KB_MODE_HEAT;
    chg.setpoint = 35;
    chg.setpoint_mode = -1;
    chg.fan = KB_FAN_LEVEL(9); // no such level: not sent
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(s_done, KB_CHG_MODE | KB_CHG_SETPOINT);
    sent = s_after;
    CHECK_INT(sent.mode_raw, 1);
    CHECK_FLOAT(sent.setpoint, 31); // as clamped

    // A status still showing the old values gets the sent ones laid over.
    shown = st;
    CHECK(!melec_status_overlay(&shown, &sent, s_done));
    CHECK_INT(melec_mode_from_raw(shown.mode_raw), KB_MODE_HEAT);
    CHECK_FLOAT(shown.setpoint, 31);
    CHECK_INT(shown.fan_raw, 0);

    // The next command builds on that: heating's setpoint is taken.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 12;
    chg.setpoint_mode = KB_MODE_HEAT;
    CHECK(cmd(&shown, &chg, 0, f));
    CHECK_INT(f[19], 0x80 + 24);

    // Once the unit reports them, the overlay ends.
    st.mode_raw = 9; // heat with i-See
    st.setpoint = 31;
    shown = st;
    CHECK(melec_status_overlay(&shown, &sent, KB_CHG_MODE | KB_CHG_SETPOINT));
}

static void test_commands(void)
{
    melec_status_t st;
    kb_change_t chg;
    uint8_t f[MELEC_FRAME_LEN];
    CHECK(status_of("status.xml", &st)); // cool, 22.5, five speeds

    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER;
    chg.power = false;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[6], 0x01);
    CHECK_INT(f[7], 0x02);
    CHECK_INT(f[8], 0);
    CHECK_INT(f[9], 0x0b); // the current mode byte rides along without its flag

    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 24;
    chg.setpoint_mode = -1;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[6], 0x04);
    CHECK_INT(f[10], 31 - 24);
    CHECK_INT(f[19], 0x80 + 48);
    chg.setpoint = 35; // over cooling's top
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[19], 0x80 + 62);
    chg.setpoint = 23.3f;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[19], 0x80 + 47); // 23.5
    // The heating setpoint while the unit cools: its one setpoint stays.
    chg.setpoint_mode = KB_MODE_HEAT;
    CHECK(!cmd(&st, &chg, 0, f));

    // Heat at 10 °C: heating's own range; the legacy scale stops at 16.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_SETPOINT;
    chg.mode = KB_MODE_HEAT;
    chg.setpoint = 8;
    chg.setpoint_mode = KB_MODE_HEAT;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[6], 0x06);
    CHECK_INT(f[9], 1);
    CHECK_INT(f[10], 31 - 16);
    CHECK_INT(f[19], 0x80 + 20);

    // Auto is written as 8; fan mode takes no setpoint.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE;
    chg.mode = KB_MODE_AUTO;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[9], 8);
    chg.mask = KB_CHG_MODE | KB_CHG_SETPOINT;
    chg.mode = KB_MODE_FAN;
    chg.setpoint = 20;
    chg.setpoint_mode = -1;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[6], 0x02);
    CHECK_INT(f[9], 7);

    // Fan: quiet, the levels, auto.
    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN;
    chg.fan = KB_FAN_QUIET;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[6], 0x08);
    CHECK_INT(f[11], 1);
    chg.fan = KB_FAN_LEVEL(1);
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[11], 2);
    chg.fan = KB_FAN_LEVEL(4);
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[11], 6);
    chg.fan = KB_FAN_LEVEL(5); // there are four
    CHECK(!cmd(&st, &chg, 0, f));
    chg.fan = KB_FAN_AUTO;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[11], 0);

    // Swing, and back to the last fixed position, or auto.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_V;
    chg.swing_v = true;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[6], 0x10);
    CHECK_INT(f[12], 7);
    chg.swing_v = false;
    CHECK(cmd(&st, &chg, 3, f));
    CHECK_INT(f[12], 3);
    CHECK(cmd(&st, &chg, 9, f));
    CHECK_INT(f[12], 0);
    chg.mask = KB_CHG_SWING_H;
    chg.swing_h = true;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[6], 0);
    CHECK_INT(f[7], 0x03);
    CHECK_INT(f[18], 12);
    chg.swing_h = false; // back to the last fixed position (3 here)
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[18], 3);
    // Without its flag the wide vane carries its current position.
    chg.mask = KB_CHG_POWER;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[18], 5);

    // Three speeds and the legacy scale: whole degrees, no quiet.
    CHECK(status_of("status_3speed.xml", &st)); // heat, 21
    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN;
    chg.fan = KB_FAN_LEVEL(3);
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[11], 5);
    chg.fan = KB_FAN_QUIET;
    CHECK(!cmd(&st, &chg, 0, f));
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 29.4f;
    chg.setpoint_mode = -1;
    CHECK(cmd(&st, &chg, 0, f));
    CHECK_INT(f[10], 31 - 28); // heating's top is 28
    CHECK_INT(f[19], 0);
}

int main(void)
{
    test_envelope();
    test_status();
    test_merge();
    test_frames();
    test_commands();
    test_overlay();
    return check_done();
}
