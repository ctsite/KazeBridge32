// SPDX-License-Identifier: GPL-3.0-or-later
//
// See kumo_tree.h. A JSON reader that never holds the reply: a stack of
// open objects and lists, and one buffer for the value being read. The
// reply is a list whose first entry holds the token and whose others hold,
// at any depth, objects named zoneTable with one unit for each serial.

#include "kumo_tree.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define DEPTH 32
#define KEY_LEN 48
#define VALUE_LEN 256

typedef enum {
    IN_OTHER = 0,
    IN_ROOT,
    IN_HEAD,        // the first entry: the token
    IN_TABLE,       // a zoneTable
    IN_UNIT,
    IN_PROFILE,     // its reportedProfile
    IN_SKIP,        // anything else inside a unit
} place_t;

typedef enum {
    S_VALUE,        // a value comes next
    S_VALUE_OR_END, // or the end of an empty list
    S_KEY_OR_END,   // a key, or the end of an empty object
    S_KEY,
    S_COLON,
    S_NEXT,         // a comma or the end
    S_STRING,
    S_ESCAPE,
    S_UNICODE,
    S_BARE,         // a number, true, false or null
    S_DONE,
    S_BAD,
} step_t;

struct km_tree {
    step_t step;
    bool is_key;                 // the string being read is a key
    struct {
        bool object;
        uint8_t place;           // place_t
    } stack[DEPTH];
    int depth;
    int root_items;              // entries of the outer list begun so far
    char key[KEY_LEN];           // the last key read
    char value[KM_TREE_TOKEN_LEN];
    size_t len;
    bool cut;                    // the value was longer than its buffer
    uint32_t unicode, high;      // a \u escape, and a first surrogate
    int hex_left;
    size_t bytes;
    bool null_root;

    char token[KM_TREE_TOKEN_LEN];
    km_rec_t *units;
    int n, cap, max, left_out;
    km_rec_t unit;               // the one being read
    km_profile_t profile;
    km_limits_t limits;
    bool have_profile;
};

km_tree_t *km_tree_new(int max_units)
{
    km_tree_t *t = calloc(1, sizeof(*t));
    if (t) {
        t->max = max_units;
    }
    return t;
}

static void wipe(void *p, size_t n)
{
    volatile char *v = p;
    while (n--) {
        *v++ = 0;
    }
}

void km_tree_free(km_tree_t *t)
{
    if (!t) {
        return;
    }
    if (t->units) {
        wipe(t->units, (size_t)t->cap * sizeof(*t->units));
        free(t->units);
    }
    wipe(t, sizeof(*t));
    free(t);
}

static place_t place(const km_tree_t *t)
{
    return t->depth ? (place_t)t->stack[t->depth - 1].place : IN_OTHER;
}

// ---- What is kept -----------------------------------------------------------------------

static void unit_begin(km_tree_t *t)
{
    memset(&t->unit, 0, sizeof(t->unit));
    km_profile_init(&t->profile);
    km_limits_init(&t->limits);
    t->have_profile = false;
    // The table's key is the serial; the unit repeats it.
    if (strlen(t->key) < sizeof(t->unit.serial) && !t->cut) {
        strcpy(t->unit.serial, t->key);
    }
}

static void unit_end(km_tree_t *t)
{
    km_rec_t *u = &t->unit;
    if (!u->serial[0]) {
        return;
    }
    if (!u->pass[0] || !u->crypto[0]) {
        u->pass[0] = u->crypto[0] = '\0'; // one without the other is no use
    }
    if (t->have_profile) {
        t->profile.ranges = !isnan(t->profile.cool_r.min) || !isnan(t->profile.heat_r.min);
        km_caps_make(&t->profile, &t->limits, &u->caps);
        u->has_caps = true;
    }
    for (int i = 0; i < t->n; i++) {
        if (!strcmp(t->units[i].serial, u->serial)) {
            t->units[i] = *u; // named twice
            return;
        }
    }
    if (t->n >= t->max) {
        t->left_out++;
        return;
    }
    if (t->n == t->cap) {
        int cap = t->cap ? t->cap * 2 : 4;
        // Not realloc: the old copy is wiped.
        km_rec_t *more = calloc((size_t)cap, sizeof(*more));
        if (!more) {
            t->step = S_BAD;
            return;
        }
        if (t->units) {
            memcpy(more, t->units, (size_t)t->n * sizeof(*more));
            wipe(t->units, (size_t)t->cap * sizeof(*t->units));
            free(t->units);
        }
        t->units = more;
        t->cap = cap;
    }
    t->units[t->n++] = *u;
}

static bool keep_text(const km_tree_t *t, const char *key, char *dst, size_t cap, bool whole)
{
    if (strcmp(t->key, key) != 0) {
        return false;
    }
    if (whole && (t->cut || strlen(t->value) >= cap)) {
        dst[0] = '\0'; // of no use in part
    } else {
        km_copy(dst, cap, t->value);
    }
    return true;
}

static float as_number(const km_tree_t *t)
{
    char *end;
    double d = strtod(t->value, &end);
    return t->value[0] && *end == '\0' ? (float)d : !strcmp(t->value, "true") ? 1 : !strcmp(t->value, "false") ? 0 : NAN;
}

static bool keep_range(const km_tree_t *t, const char *name, km_range_t *r)
{
    bool min = !strncmp(t->key, "minimum_", 8), max = !strncmp(t->key, "maximum_", 8);
    if ((!min && !max) || strcmp(t->key + 8, name) != 0) {
        return false;
    }
    float v = as_number(t);
    if (v >= 5 && v <= 40) {
        *(min ? &r->min : &r->max) = v;
    }
    return true;
}

static void range_check(km_range_t *r)
{
    if (!(r->min < r->max)) {
        r->min = r->max = NAN;
    }
}

// A string or a bare value ended: t->key names it.
static void value_end(km_tree_t *t, bool string)
{
    place_t at = place(t);
    if (at == IN_HEAD) {
        if (string && !strcmp(t->key, "token") && !t->cut) {
            strcpy(t->token, t->value);
        }
    } else if (at == IN_UNIT) {
        km_rec_t *u = &t->unit;
        if (string) {
            char mac[24];
            if (keep_text(t, "label", u->name, sizeof(u->name), false) ||
                keep_text(t, "password", u->pass, sizeof(u->pass), true) ||
                keep_text(t, "cryptoSerial", u->crypto, sizeof(u->crypto), true) ||
                keep_text(t, "firmwareVersion", u->fw, sizeof(u->fw), false)) {
                return;
            }
            if (keep_text(t, "mac", mac, sizeof(mac), true)) {
                km_mac(mac, u->mac);
            } else if (!strcmp(t->key, "serial") && !u->serial[0]) {
                keep_text(t, "serial", u->serial, sizeof(u->serial), true);
            } else if (!strcmp(t->key, "unitType")) {
                u->headless = !strcmp(t->value, "headless");
            }
        } else if (!strcmp(t->key, "minCoolSetpoint")) {
            t->limits.min_cool = as_number(t);
        } else if (!strcmp(t->key, "maxHeatSetpoint")) {
            t->limits.max_heat = as_number(t);
        } else if (!strcmp(t->key, "autoModeEnabled")) {
            t->limits.auto_on = as_number(t) > 0;
        }
    } else if (at == IN_PROFILE) {
        km_profile_t *p = &t->profile;
        float v = as_number(t);
        bool yes = v > 0;
        if (keep_range(t, "cool_or_dry_temp", &p->cool_r) || keep_range(t, "heat_temp", &p->heat_r) ||
            keep_range(t, "auto_temp", &p->auto_r)) {
            return;
        }
        if (!strcmp(t->key, "fan_speed_stages")) {
            p->fans = v > 0 && v < 100 ? (uint8_t)v : 0;
        } else if (!strcmp(t->key, "has_auto_fan_speed")) {
            p->fan_auto = yes;
        } else if (!strcmp(t->key, "has_swing_direction")) {
            p->vane_swing = yes;
        } else if (!strcmp(t->key, "has_dry_function")) {
            p->dry = yes;
        } else if (!strcmp(t->key, "has_heat_function")) {
            p->heat = yes;
        } else if (!strcmp(t->key, "has_ventilation_function")) {
            p->vent = yes;
        } else if (!strcmp(t->key, "display_setting_temp_of_dry")) {
            p->dry_target = yes;
        }
    }
}

// ---- The reader -------------------------------------------------------------------------

static void open_one(km_tree_t *t, bool object)
{
    if (t->depth >= DEPTH) {
        t->step = S_BAD;
        return;
    }
    place_t up = place(t), at = IN_OTHER;
    if (!t->depth) {
        at = object ? IN_OTHER : IN_ROOT;
    } else if (up == IN_ROOT) {
        at = object && t->root_items == 1 ? IN_HEAD : IN_OTHER;
    } else if (up == IN_TABLE) {
        at = object ? IN_UNIT : IN_OTHER;
        if (object) {
            unit_begin(t);
        }
    } else if (up == IN_UNIT) {
        at = object && !strcmp(t->key, "reportedProfile") ? IN_PROFILE : IN_SKIP;
        t->have_profile = t->have_profile || at == IN_PROFILE;
    } else if (up == IN_PROFILE || up == IN_SKIP) {
        at = IN_SKIP;
    } else if (up == IN_OTHER && object && t->stack[t->depth - 1].object && !strcmp(t->key, "zoneTable")) {
        at = IN_TABLE;
    }
    t->stack[t->depth].object = object;
    t->stack[t->depth].place = (uint8_t)at;
    t->depth++;
    t->step = object ? S_KEY_OR_END : S_VALUE_OR_END;
}

static void close_one(km_tree_t *t, bool object)
{
    if (!t->depth || t->stack[t->depth - 1].object != object) {
        t->step = S_BAD;
        return;
    }
    place_t at = place(t);
    t->depth--;
    t->step = t->depth ? S_NEXT : S_DONE;
    if (at == IN_PROFILE) {
        range_check(&t->profile.cool_r);
        range_check(&t->profile.heat_r);
        range_check(&t->profile.auto_r);
    } else if (at == IN_UNIT) {
        unit_end(t);
    }
}

static void value_begin(km_tree_t *t)
{
    t->len = 0;
    t->cut = false;
    t->value[0] = '\0';
}

static void put_byte(km_tree_t *t, unsigned char c)
{
    // Only the token may need more than VALUE_LEN.
    size_t cap = t->is_key ? KEY_LEN : place(t) == IN_HEAD ? sizeof(t->value) : VALUE_LEN;
    if (t->len + 1 >= cap) {
        t->cut = true;
        return;
    }
    t->value[t->len++] = (char)c;
    t->value[t->len] = '\0';
}

static void put_char(km_tree_t *t, uint32_t c)
{
    if (c < 0x80) {
        put_byte(t, (unsigned char)(c ? c : ' '));
    } else if (c < 0x800) {
        put_byte(t, (unsigned char)(0xC0 | c >> 6));
        put_byte(t, (unsigned char)(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
        put_byte(t, (unsigned char)(0xE0 | c >> 12));
        put_byte(t, (unsigned char)(0x80 | (c >> 6 & 0x3F)));
        put_byte(t, (unsigned char)(0x80 | (c & 0x3F)));
    } else {
        put_byte(t, (unsigned char)(0xF0 | c >> 18));
        put_byte(t, (unsigned char)(0x80 | (c >> 12 & 0x3F)));
        put_byte(t, (unsigned char)(0x80 | (c >> 6 & 0x3F)));
        put_byte(t, (unsigned char)(0x80 | (c & 0x3F)));
    }
}

static void unicode_end(km_tree_t *t)
{
    uint32_t c = t->unicode;
    t->step = S_STRING;
    if (c >= 0xD800 && c < 0xDC00) {
        t->high = c;
        return;
    }
    if (c >= 0xDC00 && c < 0xE000) {
        c = t->high ? 0x10000 + ((t->high - 0xD800) << 10) + (c - 0xDC00) : '?';
    }
    t->high = 0;
    put_char(t, c);
}

static bool blank(char c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

static void bare_end(km_tree_t *t)
{
    // Nothing but the words and numbers JSON has.
    char *end;
    bool known = !strcmp(t->value, "null") || !strcmp(t->value, "true") || !strcmp(t->value, "false");
    if (!known) {
        strtod(t->value, &end);
        if (t->cut || *end || !strchr("-0123456789", t->value[0])) {
            t->step = S_BAD;
            return;
        }
    }
    if (!t->depth) {
        t->null_root = !strcmp(t->value, "null");
        t->step = S_DONE;
        return;
    }
    value_end(t, false);
    t->step = S_NEXT;
}

// Start of a value: `c` is its first character.
static void value_first(km_tree_t *t, char c)
{
    if (place(t) == IN_ROOT) {
        t->root_items++;
    }
    if (c == '{' || c == '[') {
        open_one(t, c == '{');
    } else if (c == '"') {
        t->is_key = false;
        t->high = 0;
        value_begin(t);
        t->step = S_STRING;
    } else {
        t->is_key = false;
        value_begin(t);
        put_byte(t, (unsigned char)c);
        t->step = S_BARE;
    }
}

static void feed_one(km_tree_t *t, char c)
{
    switch (t->step) {
    case S_VALUE_OR_END:
        if (c == ']') {
            close_one(t, false);
            return;
        }
        // fall through
    case S_VALUE:
        if (!blank(c)) {
            value_first(t, c);
        }
        return;
    case S_KEY_OR_END:
        if (c == '}') {
            close_one(t, true);
            return;
        }
        // fall through
    case S_KEY:
        if (c == '"') {
            t->is_key = true;
            t->high = 0;
            value_begin(t);
            t->step = S_STRING;
        } else if (!blank(c)) {
            t->step = S_BAD;
        }
        return;
    case S_COLON:
        if (c == ':') {
            t->step = S_VALUE;
        } else if (!blank(c)) {
            t->step = S_BAD;
        }
        return;
    case S_NEXT:
        if (c == ',') {
            t->step = t->stack[t->depth - 1].object ? S_KEY : S_VALUE;
        } else if (c == '}' || c == ']') {
            close_one(t, c == '}');
        } else if (!blank(c)) {
            t->step = S_BAD;
        }
        return;
    case S_STRING:
        if (c == '\\') {
            t->step = S_ESCAPE;
        } else if (c != '"') {
            put_byte(t, (unsigned char)(c ? c : ' '));
        } else if (t->is_key) {
            // A key too long for its buffer is none this reader knows, and
            // is kept from passing for one.
            strcpy(t->key, t->cut ? "" : t->value);
            t->step = S_COLON;
        } else {
            if (t->depth) {
                value_end(t, true);
            }
            t->step = t->depth ? S_NEXT : S_DONE;
        }
        return;
    case S_ESCAPE:
        t->step = S_STRING;
        if (c == 'u') {
            t->unicode = 0;
            t->hex_left = 4;
            t->step = S_UNICODE;
        } else if (strchr("\"\\/", c) && c) {
            put_byte(t, (unsigned char)c);
        } else if (strchr("bfnrt", c) && c) {
            put_byte(t, ' ');
        } else {
            t->step = S_BAD;
        }
        return;
    case S_UNICODE: {
        int d = c >= '0' && c <= '9'   ? c - '0'
                : c >= 'a' && c <= 'f' ? c - 'a' + 10
                : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                       : -1;
        if (d < 0) {
            t->step = S_BAD;
            return;
        }
        t->unicode = t->unicode << 4 | (uint32_t)d;
        if (!--t->hex_left) {
            unicode_end(t);
        }
        return;
    }
    case S_BARE:
        if (blank(c) || c == ',' || c == '}' || c == ']') {
            bare_end(t);
            if (t->step == S_NEXT) {
                feed_one(t, c);
            } else if (t->step == S_DONE && !blank(c)) {
                t->step = S_BAD;
            }
        } else {
            put_byte(t, (unsigned char)c);
        }
        return;
    case S_DONE:
        if (!blank(c)) {
            t->step = S_BAD;
        }
        return;
    case S_BAD:
        return;
    }
}

void km_tree_feed(km_tree_t *t, const char *data, size_t len)
{
    t->bytes += len;
    if (t->bytes > KM_TREE_MAX_BYTES) {
        t->step = S_BAD;
    }
    for (size_t i = 0; i < len && t->step != S_BAD; i++) {
        feed_one(t, data[i]);
    }
}

// ---- What came out ------------------------------------------------------------------------

// The reply's end is the end of a bare `null` too: nothing follows it.
static bool root_null(const km_tree_t *t)
{
    return (t->step == S_DONE && t->null_root) || (t->step == S_BARE && !t->depth && !strcmp(t->value, "null"));
}

bool km_tree_whole(const km_tree_t *t)
{
    return t->step == S_DONE && t->root_items > 0;
}

const char *km_tree_token(const km_tree_t *t)
{
    return km_tree_whole(t) ? t->token : "";
}

int km_tree_units(const km_tree_t *t, const km_rec_t **units)
{
    *units = t->units;
    return km_tree_whole(t) ? t->n : 0;
}

int km_tree_left_out(const km_tree_t *t)
{
    return t->left_out;
}

size_t km_tree_bytes(const km_tree_t *t)
{
    return t->bytes;
}

km_rec_t *km_tree_take(km_tree_t *t, int *n)
{
    *n = km_tree_whole(t) ? t->n : 0;
    if (!*n) {
        return NULL;
    }
    km_rec_t *u = t->units;
    t->units = NULL;
    t->n = t->cap = 0;
    return u;
}

km_sign_t km_tree_verdict(int http, const km_tree_t *t)
{
    if (http == 200) {
        return km_tree_token(t)[0] ? KM_SIGN_OK : root_null(t) ? KM_SIGN_REFUSED : KM_SIGN_TROUBLE;
    }
    return http == 401 || http == 403 ? KM_SIGN_REFUSED
           : http == 429              ? KM_SIGN_LOCKED
           : http == 500              ? KM_SIGN_COUNTRY
                                      : KM_SIGN_TROUBLE;
}
