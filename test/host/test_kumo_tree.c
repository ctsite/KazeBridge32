// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the reader of a v2 sign-in's reply (kb_int_kumo).
// fixtures/kumo/v2_login.json is made up: units at depth 0, 1 and 5, with
// schedules that name the same keys again to be passed over.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "kumo_tree.h"

static km_tree_t *read_in(const char *s, size_t len, size_t piece, int max)
{
    km_tree_t *t = km_tree_new(max);
    for (size_t i = 0; i < len; i += piece) {
        km_tree_feed(t, s + i, len - i < piece ? len - i : piece);
    }
    return t;
}

static km_tree_t *read_text(const char *s, int max)
{
    return read_in(s, strlen(s), 1, max);
}

static const km_rec_t *find(const km_rec_t *u, int n, const char *serial)
{
    for (int i = 0; i < n; i++) {
        if (!strcmp(u[i].serial, serial)) {
            return &u[i];
        }
    }
    static const km_rec_t none;
    return &none;
}

static void check_fixture(const km_tree_t *t)
{
    const km_rec_t *u;
    CHECK(km_tree_whole(t));
    CHECK_STR(km_tree_token(t), "made-up-session-token");
    CHECK_INT(km_tree_units(t, &u), 4);
    CHECK_INT(km_tree_left_out(t), 0);
    int n = km_tree_units(t, &u);

    const km_rec_t *a = find(u, n, "0000A1B2C3E1");
    CHECK_STR(a->name, "Living \"big\" room");
    CHECK_STR(a->mac, "02005e005301");
    CHECK_STR(a->pass, "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwd");
    CHECK_STR(a->crypto, "0123000102030405ee");
    CHECK_STR(a->fw, "02.06.12");
    CHECK(!a->headless);
    CHECK(a->has_caps);
    CHECK_INT(a->caps.modes, 0x1F);
    CHECK_INT(a->caps.fans, 5);
    CHECK(a->caps.fan_auto && a->caps.swing && a->caps.dry_target);
    CHECK_FLOAT(a->caps.heat.min, 10);
    CHECK_FLOAT(a->caps.autom.max, 31);

    CHECK(find(u, n, "0000A1B2C3E2")->headless);

    const km_rec_t *deep = find(u, n, "0000A1B2C3E3");
    CHECK_STR(deep->name, "Dachgescho\xC3\x9F \xE5\xAF\x9D\xE5\xAE\xA4");
    CHECK_STR(deep->crypto, "0123000102030405f1");
    CHECK_INT(deep->caps.modes & KB_MODE_BIT(KB_MODE_AUTO), 0); // autoModeEnabled is false
    CHECK_FLOAT(deep->caps.cool.min, 18);
    CHECK_FLOAT(deep->caps.heat.max, 28);

    const km_rec_t *half = find(u, n, "0000A1B2C3E4");
    CHECK_STR(half->name, "No secret");
    CHECK_STR(half->pass, "");
    CHECK_STR(half->crypto, ""); // one of the two is no use
}

static void test_fixture(void)
{
    size_t len;
    char *s = check_read_file("fixtures/kumo/v2_login.json", &len);
    CHECK(s != NULL);
    if (!s) {
        return;
    }
    static const size_t PIECE[] = {1, 7, 1460, 1 << 20};
    for (int i = 0; i < 4; i++) {
        km_tree_t *t = read_in(s, len, PIECE[i], 24);
        check_fixture(t);
        CHECK_INT(km_tree_bytes(t), len);
        CHECK_INT(km_tree_verdict(200, t), KM_SIGN_OK);
        int n;
        km_rec_t *u = km_tree_take(t, &n);
        CHECK_INT(n, 4);
        CHECK(u != NULL);
        free(u);
        km_tree_free(t);
    }
    // Cut off anywhere: nothing, rather than some.
    for (size_t cut = 0; cut < len; cut += len / 97 + 1) {
        km_tree_t *t = read_in(s, cut, 512, 24);
        const km_rec_t *u;
        CHECK(!km_tree_whole(t));
        CHECK_INT(km_tree_units(t, &u), 0);
        CHECK_STR(km_tree_token(t), "");
        CHECK(km_tree_verdict(200, t) != KM_SIGN_OK);
        km_tree_free(t);
    }
    free(s);
}

static void test_order(void)
{
    // The two secrets in any order and place, and a serial from either spot.
    static const char *const TEXT[] = {
        "[{\"token\":\"t\"},{},{\"zoneTable\":{\"S1\":{\"password\":\"cA==\",\"cryptoSerial\":\"00\",\"label\":\"A\"}}}]",
        "[{\"token\":\"t\"},{},{\"zoneTable\":{\"S1\":{\"cryptoSerial\":\"00\",\"label\":\"A\",\"password\":\"cA==\"}}}]",
        " [ { \"token\" : \"t\" } , { \"zoneTable\" : { \"S1\" : { \"label\" : \"\\u0041\" , \"password\" : \"cA\\u003d=\","
        " \"cryptoSerial\" : \"00\" } } } ]\r\n",
        "[{\"token\":\"t\"},[[{\"zoneTable\":{\"\":{\"serial\":\"S1\",\"label\":\"A\",\"password\":\"cA==\","
        "\"cryptoSerial\":\"00\",\"x\":[{\"label\":\"B\"}]}}}]]]",
    };
    for (int i = 0; i < 4; i++) {
        km_tree_t *t = read_text(TEXT[i], 4);
        const km_rec_t *u;
        CHECK_INT(km_tree_units(t, &u), 1);
        if (km_tree_units(t, &u) == 1) {
            CHECK_STR(u[0].serial, "S1");
            CHECK_STR(u[0].name, "A");
            CHECK_STR(u[0].pass, "cA==");
            CHECK_STR(u[0].crypto, "00");
            CHECK(!u[0].has_caps);
        }
        km_tree_free(t);
    }
    // One without the other, either way, and one too long to be real.
    char big[800];
    snprintf(big, sizeof(big), "[{\"token\":\"t\"},{\"zoneTable\":{\"S1\":{\"password\":\"%0200d\",\"cryptoSerial\":\"00\"}}}]", 1);
    const char *const HALF[] = {
        "[{\"token\":\"t\"},{\"zoneTable\":{\"S1\":{\"password\":\"cA==\"}}}]",
        "[{\"token\":\"t\"},{\"zoneTable\":{\"S1\":{\"cryptoSerial\":\"00\",\"password\":null}}}]", big};
    for (int i = 0; i < 3; i++) {
        km_tree_t *t = read_text(HALF[i], 4);
        const km_rec_t *u;
        CHECK_INT(km_tree_units(t, &u), 1);
        if (km_tree_units(t, &u) == 1) {
            CHECK_STR(u[0].pass, "");
            CHECK_STR(u[0].crypto, "");
        }
        km_tree_free(t);
    }
}

static void test_text(void)
{
    // A surrogate pair, a lone half, and a name longer than its place.
    km_tree_t *t = read_text("[{\"token\":\"t\"},{\"zoneTable\":{\"S1\":{\"label\":\"\\ud83d\\ude00 \\udc00 \\n\\/\"}}}]", 4);
    const km_rec_t *u;
    CHECK_INT(km_tree_units(t, &u), 1);
    CHECK_STR(u ? u[0].name : NULL, "\xF0\x9F\x98\x80 ?  /");
    km_tree_free(t);

    char s[1200] = "[{\"token\":\"t\"},{\"zoneTable\":{\"S1\":{\"label\":\"";
    for (int i = 0; i < 150; i++) {
        strcat(s, "\xE5\xAE\xA4");
    }
    strcat(s, "\"}}}]");
    t = read_text(s, 4);
    CHECK_INT(km_tree_units(t, &u), 1);
    CHECK_INT(u ? strlen(u[0].name) : 0, 63); // 21 whole characters
    km_tree_free(t);
}

static void test_limits(void)
{
    // More units than are kept: the rest are counted.
    char *s = malloc(20000);
    strcpy(s, "[{\"token\":\"t\"},{\"zoneTable\":{");
    for (int i = 0; i < 33; i++) {
        sprintf(s + strlen(s), "%s\"S%02d\":{\"label\":\"u\"}", i ? "," : "", i);
    }
    strcat(s, "}}]");
    km_tree_t *t = read_text(s, 32);
    const km_rec_t *u;
    CHECK_INT(km_tree_units(t, &u), 32);
    CHECK_INT(km_tree_left_out(t), 1);
    km_tree_free(t);

    // Nesting: 32 is the most, one more is refused.
    for (int depth = 32; depth <= 33; depth++) {
        s[0] = '\0';
        for (int i = 0; i < depth; i++) {
            strcat(s, "[");
        }
        for (int i = 0; i < depth; i++) {
            strcat(s, "]");
        }
        t = read_text(s, 4);
        CHECK_INT(km_tree_whole(t), depth == 32);
        km_tree_free(t);
    }

    // More than a megabyte is no sign-in reply.
    t = km_tree_new(4);
    km_tree_feed(t, "[", 1);
    memset(s, ' ', 20000);
    for (int i = 0; i < 60; i++) {
        km_tree_feed(t, s, 20000);
    }
    km_tree_feed(t, "1]", 2);
    CHECK(!km_tree_whole(t));
    km_tree_free(t);
    free(s);
}

static void test_verdict(void)
{
    static const struct {
        int http;
        const char *body;
        km_sign_t want;
    } CASE[] = {
        {200, "null", KM_SIGN_REFUSED},
        {200, " null\n", KM_SIGN_REFUSED},
        {401, "", KM_SIGN_REFUSED},
        {403, "<html>", KM_SIGN_REFUSED},
        {429, "", KM_SIGN_LOCKED},
        {500, "{\"error\":\"internalError\"}", KM_SIGN_COUNTRY},
        {502, "<html>", KM_SIGN_TROUBLE},
        {200, "", KM_SIGN_TROUBLE},
        {200, "nul", KM_SIGN_TROUBLE},
        {200, "[]", KM_SIGN_TROUBLE},
        {200, "[false]", KM_SIGN_TROUBLE},
        {200, "[{\"token\":\"\"}]", KM_SIGN_TROUBLE},
        {200, "[{\"token\":\"t\"}", KM_SIGN_TROUBLE},
        {200, "[{\"token\":\"t\"}] x", KM_SIGN_TROUBLE},
        {200, "{\"token\":\"t\"}", KM_SIGN_TROUBLE},
        {200, "[{\"token\":\"t\"}]", KM_SIGN_OK},
        {200, "<!DOCTYPE html>", KM_SIGN_TROUBLE},
    };
    for (size_t i = 0; i < sizeof(CASE) / sizeof(CASE[0]); i++) {
        km_tree_t *t = read_text(CASE[i].body, 4);
        km_sign_t v = km_tree_verdict(CASE[i].http, t);
        if (v != CASE[i].want) {
            fprintf(stderr, "case %d: HTTP %d %s\n", (int)i, CASE[i].http, CASE[i].body);
        }
        CHECK_INT(v, CASE[i].want);
        const km_rec_t *u;
        CHECK_INT(km_tree_units(t, &u), 0);
        km_tree_free(t);
    }
}

static void test_garbage(void)
{
    static const char *const BAD[] = {"[}", "[1,,]x", "[{\"a\" 1}]", "[{a:1}]", "[\"\\q\"]", "[\"\\u00g0\"]", "[tru]",
                                      "[1}", "[+1]", "[1 2]", "[{\"a\":1,}x]"};
    for (size_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) {
        km_tree_t *t = read_text(BAD[i], 4);
        if (km_tree_whole(t)) {
            fprintf(stderr, "taken: %s\n", BAD[i]);
        }
        CHECK(!km_tree_whole(t));
        km_tree_free(t);
    }
    // Random damage to a real reply must do no more than fail.
    size_t len;
    char *s = check_read_file("fixtures/kumo/v2_login.json", &len);
    srand(1);
    for (int round = 0; s && round < 400; round++) {
        char *c = malloc(len);
        memcpy(c, s, len);
        for (int k = 0; k < 6; k++) {
            c[(size_t)rand() % len] = (char)rand();
        }
        km_tree_free(read_in(c, len, (size_t)(rand() % 700) + 1, 24));
        free(c);
    }
    free(s);
    km_tree_free(NULL);
}

int main(void)
{
    test_fixture();
    test_order();
    test_text();
    test_limits();
    test_verdict();
    test_garbage();
    return check_done();
}
