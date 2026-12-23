// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the ECHONET Lite integration's pure parts: frames,
// property maps, node identities, and the home air conditioner class both
// ways. Identifiers are made up.

#include <math.h>
#include <string.h>

#include "check.h"
#include "el_proto.h"

static size_t hex(const char *s, uint8_t *out)
{
    size_t n = 0;
    unsigned v;
    for (; s[0] && s[1] && sscanf(s, "%2x", &v) == 1; s += 2) {
        out[n++] = (uint8_t)v;
    }
    return n;
}

static bool parse(const char *s, uint8_t *buf, el_frame_t *f)
{
    return el_parse(buf, hex(s, buf), f);
}

static void test_frames(void)
{
    uint8_t b[256];
    el_frame_t f;
    el_prop_t p;
    // An air conditioner answering that it is on.
    CHECK(parse("1081000101300105ff017201800130", b, &f));
    CHECK_INT(f.tid, 1);
    CHECK_INT(f.from, 0x013001);
    CHECK_INT(f.to, EL_OBJ_CONTROLLER);
    CHECK_INT(f.esv, EL_GET_RES);
    CHECK_INT(EL_CLASS(f.from), EL_CLASS_AC);
    CHECK(el_find(&f, 0x80, &p) && p.len == 1 && p.data[0] == 0x30);
    CHECK(!el_find(&f, 0xB0, &p) && p.len == 0);
    // Cut off, or not a frame of format 1.
    CHECK(!parse("1081000101300105ff01720180", b, &f));
    CHECK(!parse("1081000101300105ff0172018002" "30", b, &f));
    CHECK(!parse("1081000101300105ff0172028001" "30", b, &f));
    CHECK(!parse("10810001", b, &f));
    CHECK(!parse("1082000101300105ff017201800130", b, &f));
    CHECK(!parse("", b, &f));
    // Bytes after the properties are left alone.
    CHECK(parse("1081000101300105ff0172018001300000", b, &f));
    CHECK_INT(f.props_len, 3);
    // Refused properties come without data.
    CHECK(parse("1081000201300105ff015202800130be00", b, &f));
    CHECK(el_find(&f, 0xBE, &p) && p.len == 0);

    // Who is there: a Get of every node's instance list.
    uint8_t want[32], out[64];
    size_t n = hex("1081123405ff010ef0016201d600", want);
    el_build_t bd;
    el_begin(&bd, out, sizeof(out), 0x1234, EL_OBJ_CONTROLLER, EL_OBJ_NODE, EL_GET);
    el_add(&bd, EL_EPC_INSTANCES, NULL, 0);
    CHECK_INT(bd.len, n);
    CHECK(memcmp(out, want, n) == 0);
    // Turn on and cool.
    n = hex("1081000705ff010130016102800130b00142", want);
    el_begin(&bd, out, sizeof(out), 7, EL_OBJ_CONTROLLER, 0x013001, EL_SETC);
    el_add(&bd, 0x80, (const uint8_t[]){0x30}, 1);
    el_add(&bd, 0xB0, (const uint8_t[]){0x42}, 1);
    CHECK_INT(bd.len, n);
    CHECK(memcmp(out, want, n) == 0);
    // One that doesn't fit is no frame, whatever is added after.
    el_begin(&bd, out, 14, 7, EL_OBJ_CONTROLLER, 0x013001, EL_SETC);
    el_add(&bd, 0x80, (const uint8_t[]){0x30}, 1);
    CHECK_INT(bd.len, 0);
    el_add(&bd, 0x80, NULL, 0);
    CHECK_INT(bd.len, 0);
}

static int map_count(const el_map_t *m)
{
    int n = 0;
    for (int e = 0x80; e <= 0xFF; e++) {
        n += el_map_has(m, (uint8_t)e);
    }
    return n;
}

static void test_maps(void)
{
    uint8_t b[32];
    el_map_t m;
    CHECK(el_map_read(b, hex("03808182", b), &m));
    CHECK_INT(map_count(&m), 3);
    CHECK(el_map_has(&m, 0x80) && el_map_has(&m, 0x82) && !el_map_has(&m, 0x83));
    CHECK(el_map_read(b, hex("00", b), &m) && map_count(&m) == 0);
    CHECK(!el_map_read(b, 0, &m));
    CHECK(!el_map_read(b, hex("03ff", b), &m));
    CHECK(!el_map_read(b, hex("10ff", b), &m));
    // The table form: a byte per last digit, a bit per first.
    CHECK(el_map_read(b, hex("1003000000000000000000000000000000", b), &m));
    CHECK(map_count(&m) == 2 && el_map_has(&m, 0x80) && el_map_has(&m, 0x90));
    CHECK(el_map_read(b, hex("160b010109000000010101030303030303", b), &m));
    CHECK_INT(map_count(&m), 0x16);
    static const uint8_t HAS[] = {0x80, 0x81, 0x82, 0x83, 0x87, 0x88, 0x89, 0x8A, 0x8B, 0x8C, 0x8D,
                                  0x8E, 0x8F, 0x90, 0x9A, 0x9B, 0x9C, 0x9D, 0x9E, 0x9F, 0xB0, 0xB3};
    for (size_t i = 0; i < sizeof(HAS); i++) {
        CHECK(el_map_has(&m, HAS[i]));
    }
    CHECK(!el_map_has(&m, 0x30)); // not a property at all
}

static void text(const char *s, size_t len, const char *want)
{
    char out[33];
    el_text(&(el_prop_t){.epc = 0x8C, .len = (uint8_t)len, .data = (const uint8_t *)s}, out, sizeof(out));
    CHECK_STR(out, want);
}

static void test_nodes(void)
{
    uint8_t id[EL_NODE_ID_LEN];
    const uint8_t mac[6] = {0x02, 0, 0, 0xA1, 0, 0x0B};
    char out[EL_LOCAL_ID_LEN];
    size_t n = hex("fe00000b0000013001020000a1000b0000", id);
    CHECK_INT(n, EL_NODE_ID_LEN);
    CHECK(el_node_id_ok(id, n));
    CHECK(el_local_id(id, n, mac, 0x013001, out));
    char first[EL_LOCAL_ID_LEN];
    snprintf(first, sizeof(first), "%s", out);
    CHECK_INT(strlen(out), 21);
    CHECK_STR(out + 16, "-3001");
    // This value is for good: another would make every unit a new one.
    CHECK_STR(out, "56cf0ec899de39be-3001");
    // With the integration's name it fits Matter's UniqueID, 32 characters.
    CHECK(strlen(EL_INTEGRATION_ID ":") + strlen(out) <= 32);
    // Two units behind one node, such as a gateway, differ by instance.
    CHECK(el_local_id(id, n, mac, 0x013002, out));
    CHECK_STR(out + 16, "-3002");
    CHECK(!memcmp(out, first, 16));
    // The number decides, whatever the MAC address: it may be unknown.
    CHECK(el_local_id(id, n, NULL, 0x013001, out));
    CHECK_STR(out, first);
    // Another node.
    id[16] = 1;
    CHECK(el_local_id(id, n, mac, 0x013001, out) && memcmp(out, first, 16));
    // Not the maker's own number: never set, or drawn at random.
    id[0] = 0x00;
    CHECK(!el_node_id_ok(id, n));
    id[0] = 0xFF;
    CHECK(!el_node_id_ok(id, n));
    // No number, or one of zeros: the MAC address.
    CHECK(el_local_id(NULL, 0, mac, 0x013001, out));
    CHECK_STR(out, "m020000a1000b-3001");
    n = hex("fe00000b00000000000000000000000000", id);
    CHECK(!el_node_id_ok(id, n));
    CHECK(el_local_id(id, n, mac, 0x013001, out));
    CHECK_STR(out, "m020000a1000b-3001");
    CHECK(!el_local_id(id, n, NULL, 0x013001, out) && !out[0]);

    // An air conditioner, a light and a purifier; a list cut short.
    uint8_t b[16];
    uint32_t objs[EL_NODE_OBJS];
    n = hex("03013001029101013501", b);
    CHECK_INT(el_air_objects(&(el_prop_t){.len = (uint8_t)n, .data = b}, objs, EL_NODE_OBJS), 2);
    CHECK(objs[0] == 0x013001 && objs[1] == 0x013501);
    CHECK_INT(el_air_objects(&(el_prop_t){.len = (uint8_t)n, .data = b}, objs, 1), 1);
    CHECK_INT(el_air_objects(&(el_prop_t){.len = 5, .data = b}, objs, EL_NODE_OBJS), 1);
    CHECK_INT(el_air_objects(&(el_prop_t){0}, objs, EL_NODE_OBJS), 0);

    CHECK_STR(el_maker(EL_MAKER_PANASONIC), "Panasonic");
    CHECK_STR(el_maker(0x000008), "Daikin");
    CHECK_STR(el_maker(0xFFFFFF), "");
    const uint8_t code[] = {0, 0, 0x0B};
    CHECK_INT(el_maker_code(&(el_prop_t){.len = 3, .data = code}), EL_MAKER_PANASONIC);
    CHECK_INT(el_maker_code(&(el_prop_t){.len = 2, .data = code}), 0);

    text("CS-X404D2\0\0\0", 12, "CS-X404D2");
    text("  AB 12  ", 9, "AB 12");
    text("CS-0000OOOO\0", 12, ""); // a placeholder
    text("CS-X400D2", 9, "CS-X400D2");
    text("\0\0\0\0", 4, "");
    text("\xFF\xFF", 2, "");
    text("", 0, "");
}

// A Panasonic of the kind whose adapter has automatic louvres (A1) and a
// position (A4) but no swing setting (A3).
static const uint8_t PANA_SET[] = {0x80, 0x8F, 0xA0, 0xA1, 0xA4, 0xB0, 0xB3};
static const uint8_t PANA_GET[] = {0x80, 0x84, 0x85, 0x8F, 0xA0, 0xA1, 0xA4, 0xB0, 0xB3, 0xBA, 0xBB, 0xBE};

static el_map_t map_of(const uint8_t *list, size_t n)
{
    uint8_t b[33];
    el_map_t m;
    b[0] = (uint8_t)n;
    memcpy(b + 1, list, n);
    CHECK(el_map_read(b, n + 1, &m));
    return m;
}

static void test_ac_read(void)
{
    el_map_t get = map_of(PANA_GET, sizeof(PANA_GET)), set = map_of(PANA_SET, sizeof(PANA_SET));
    uint8_t list[EL_AC_POLL_MAX], b[256];
    CHECK_INT(el_ac_poll_list(&get, list), sizeof(PANA_GET));
    CHECK_INT(list[0], 0x80);

    el_ac_t ac;
    el_ac_init(&ac);
    el_frame_t f;
    CHECK(parse("1081000101300105ff01720c"
                "800130" "b00143" "b30116" "a00133" "a10143" "a40143" "8f0142" "bb0115" "ba012d" "be01fb" "840201f4"
                "85040001e240",
                b, &f));
    el_ac_take(&ac, &f);
    kb_state_t s;
    kb_caps_t c;
    kb_state_init(&s);
    memset(&c, 0, sizeof(c));
    el_ac_to_kb(&ac, &get, &set, EL_MAKER_PANASONIC, &s, &c);
    CHECK(s.power && s.mode == KB_MODE_HEAT);
    CHECK_FLOAT(s.setpoint[KB_MODE_HEAT], 22);
    CHECK_FLOAT(s.setpoint[KB_MODE_COOL], 22);
    CHECK_FLOAT(s.setpoint[KB_MODE_FAN], NAN);
    CHECK_INT(s.fan, KB_FAN_L2);
    CHECK(s.swing_v && !s.swing_h);
    CHECK_FLOAT(s.room_temp, 21);
    CHECK_FLOAT(s.outdoor_temp, -5);
    CHECK_FLOAT(s.humidity, 45);
    CHECK_FLOAT(s.power_w, 500);
    CHECK_FLOAT(ac.energy_wh, 123456);
    CHECK_INT(s.features, 0);
    CHECK_INT(c.modes, (1 << KB_MODE_COUNT) - 1);
    CHECK(c.setpoint_min == 16 && c.setpoint_max == 30 && c.setpoint_step == 1);
    CHECK(c.fan_control && c.fan_auto && c.fan_quiet && c.fan_levels == 4);
    CHECK(c.swing_v && !c.swing_h);
    CHECK(c.room_temp && c.outdoor_temp && c.humidity && c.power_meter && c.energy);
    CHECK_INT(c.features, KB_FEAT_ECONO);

    // A notification changes only what it names; "other" keeps the mode, an
    // unknown target empties it, and a reading over its range is none.
    CHECK(parse("1081000001300105ff017304" "b00140" "b301fd" "bb017e" "be00", b, &f));
    el_ac_take(&ac, &f);
    el_ac_to_kb(&ac, &get, &set, EL_MAKER_PANASONIC, &s, &c);
    CHECK(s.power && s.mode == KB_MODE_HEAT);
    CHECK_FLOAT(s.setpoint[KB_MODE_HEAT], NAN);
    CHECK_FLOAT(s.setpoint[KB_MODE_COOL], 22);
    CHECK_FLOAT(s.room_temp, NAN);
    CHECK_FLOAT(s.outdoor_temp, -5);
    CHECK(parse("1081000001300105ff017303" "800131" "8502ffff" "8402fffe", b, &f));
    el_ac_take(&ac, &f);
    CHECK(!ac.power && isnan(ac.power_w));
    CHECK_FLOAT(ac.energy_wh, 123456); // of another length: not read

    // Another maker's: every level, silent and high speed by their own
    // property, and swing by A3.
    static const uint8_t SET[] = {0x80, 0xA0, 0xA3, 0xA5, 0xB0, 0xB2, 0xB3};
    set = map_of(SET, sizeof(SET));
    CHECK(parse("1081000101300105ff017204" "800130" "a00138" "a30143" "b20142", b, &f));
    el_ac_take(&ac, &f);
    el_ac_to_kb(&ac, &get, &set, 0x000005, &s, &c);
    CHECK_INT(s.fan, KB_FAN_LEVEL(8));
    CHECK(s.swing_v && s.swing_h && c.swing_v && c.swing_h);
    CHECK_INT(s.features, KB_FEAT_POWERFUL);
    CHECK(c.fan_levels == 8 && c.fan_quiet && c.features == KB_FEAT_POWERFUL);
    ac.speed = 0x43;
    el_ac_to_kb(&ac, &get, &set, 0x000005, &s, &c);
    CHECK_INT(s.fan, KB_FAN_QUIET);
}

static void sets(const el_ac_t *ac, const el_map_t *set, uint32_t maker, uint8_t vpos, const kb_change_t *chg, const char *want)
{
    el_set_t out[EL_AC_SET_MAX];
    int n = el_ac_sets(ac, set, maker, vpos, chg, out);
    char s[EL_AC_SET_MAX * 5 + 1] = "";
    for (int i = 0; i < n; i++) {
        snprintf(s + strlen(s), 6, "%s%02x%02x", i ? " " : "", out[i].epc, out[i].value);
    }
    CHECK_STR(s, want);
}

static void test_ac_write(void)
{
    el_map_t pana = map_of(PANA_SET, sizeof(PANA_SET));
    static const uint8_t SET[] = {0x80, 0xA0, 0xA3, 0xA5, 0xB0, 0xB2, 0xB3};
    el_map_t other = map_of(SET, sizeof(SET));
    el_ac_t ac;
    el_ac_init(&ac);
    ac.have_power = true;
    ac.mode = 0x42;
    ac.target = 26;
    kb_change_t c = {.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT, .power = true, .mode = KB_MODE_HEAT,
                     .setpoint = 21.5f, .setpoint_mode = -1};
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0, &c, "8030 b043 b316");
    c.setpoint = 45;
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0, &c, "8030 b043 b31e");
    // A target for a mode the unit isn't in is not sent.
    c = (kb_change_t){.mask = KB_CHG_SETPOINT, .setpoint = 21, .setpoint_mode = KB_MODE_HEAT};
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0, &c, "");
    // Off comes last.
    c = (kb_change_t){.mask = KB_CHG_POWER | KB_CHG_FAN, .power = false, .fan = KB_FAN_QUIET};
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0, &c, "a031 8031");
    c = (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_LEVEL(4)};
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0, &c, "a036");
    // Swing off puts the louvre back where it was.
    ac.dir = 0x43;
    c = (kb_change_t){.mask = KB_CHG_SWING_V, .swing_v = false};
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0x44, &c, "a142 a444");
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0, &c, "a142 a443");
    c.swing_v = true;
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0x44, &c, "a143");
    // One axis keeps the other.
    ac.dir = 0;
    ac.swing = 0x43;
    c.swing_v = false;
    sets(&ac, &other, 0x000005, 0, &c, "a342");
    // Silent and high speed share a property; a fan speed ends silent.
    ac.speed = 0x43;
    c = (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_AUTO};
    sets(&ac, &other, 0x000005, 0, &c, "a041 b241");
    c.fan = KB_FAN_QUIET;
    ac.speed = 0x41;
    sets(&ac, &other, 0x000005, 0, &c, "b243");
    c = (kb_change_t){.mask = KB_CHG_FEATURES, .feature_mask = KB_FEAT_POWERFUL, .feature_values = KB_FEAT_POWERFUL};
    sets(&ac, &other, 0x000005, 0, &c, "b242");
    c.feature_values = 0;
    sets(&ac, &other, 0x000005, 0, &c, "");
    c = (kb_change_t){.mask = KB_CHG_FEATURES, .feature_mask = KB_FEAT_ECONO, .feature_values = KB_FEAT_ECONO};
    sets(&ac, &pana, EL_MAKER_PANASONIC, 0, &c, "8f41");

    el_ac_apply(&ac, &(el_set_t){0xB3, 24});
    el_ac_apply(&ac, &(el_set_t){0x80, 0x31});
    CHECK(ac.target == 24 && !ac.power);
}

int main(void)
{
    test_frames();
    test_maps();
    test_nodes();
    test_ac_read();
    test_ac_write();
    return check_done();
}
