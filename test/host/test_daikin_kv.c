// SPDX-License-Identifier: GPL-3.0-or-later
//
// key=value parsing, URL coding and the in-place JSON scanner.

#include <stdint.h>
#include <stdlib.h>

#include "check.h"
#include "daikin_json.h"
#include "daikin_kv.h"

static void test_kv(void)
{
    char body[] = "ret=OK,pow=1,name=%41,zone_name=a,b,c,stemp=25.0,pow=0\r\n";
    dk_kv_t kv;
    dk_kv_parse(body, ',', &kv);
    CHECK_STR(dk_kv_get(&kv, "ret"), "OK");
    // A repeated key: the last one wins.
    CHECK_STR(dk_kv_get(&kv, "pow"), "0");
    CHECK_STR(dk_kv_get(&kv, "name"), "%41");
    // Segments without a key belong to the previous value.
    CHECK_STR(dk_kv_get(&kv, "zone_name"), "a,b,c");
    CHECK_STR(dk_kv_get(&kv, "stemp"), "25.0");
    CHECK(dk_kv_get(&kv, "missing") == NULL);
    CHECK(dk_kv_is(&kv, "ret", "OK"));
    CHECK(!dk_kv_is(&kv, "missing", "OK"));

    char amp[] = "opmode=1&settemp=24.0&errcode=&zone=128\n";
    dk_kv_parse(amp, '&', &kv);
    CHECK_INT(kv.n, 4);
    CHECK_STR(dk_kv_get(&kv, "errcode"), "");
    CHECK_STR(dk_kv_get(&kv, "zone"), "128");

    char odd[] = "=x,a b=1,ok=2";
    dk_kv_parse(odd, ',', &kv);
    CHECK_INT(kv.n, 1);
    CHECK_STR(dk_kv_get(&kv, "ok"), "2");

    // More pairs than fit: the rest is dropped, the last value stays whole.
    char many[DK_KV_MAX * 6 + 16];
    size_t n = 0;
    for (int i = 0; i < DK_KV_MAX + 5; i++) {
        n += (size_t)snprintf(many + n, sizeof(many) - n, "%sk%d=%d", i ? "," : "", i, i % 10);
    }
    dk_kv_parse(many, ',', &kv);
    CHECK_INT(kv.n, DK_KV_MAX);
    CHECK_STR(kv.val[DK_KV_MAX - 1], "5");

    char empty[] = "";
    dk_kv_parse(empty, ',', &kv);
    CHECK_INT(kv.n, 0);
}

static void test_num(void)
{
    float v = 0;
    CHECK(dk_parse_num("25.0", &v));
    CHECK_FLOAT(v, 25.0);
    CHECK(dk_parse_num("-5", &v));
    CHECK_FLOAT(v, -5.0);
    CHECK(dk_parse_num("12abc", &v));
    CHECK_FLOAT(v, 12.0);
    CHECK(!dk_parse_num("-", &v));
    CHECK(!dk_parse_num("--", &v));
    CHECK(!dk_parse_num("M", &v));
    CHECK(!dk_parse_num("", &v));
    CHECK(!dk_parse_num(NULL, &v));
}

static void test_url(void)
{
    char out[64];
    CHECK(dk_url_decode("%4c%69%76%69%6e%67%20%52%6f%6f%6d", out, sizeof(out)));
    CHECK_STR(out, "Living Room");
    CHECK(dk_url_decode("%e5%ae%a2%e5%bb%b3", out, sizeof(out)));
    CHECK_STR(out, "\xe5\xae\xa2\xe5\xbb\xb3");
    // '+' stays.
    CHECK(dk_url_decode("a+b", out, sizeof(out)));
    CHECK_STR(out, "a+b");
    // Malformed escape or invalid UTF-8: the raw text.
    CHECK(!dk_url_decode("100%", out, sizeof(out)));
    CHECK_STR(out, "100%");
    CHECK(!dk_url_decode("%zz", out, sizeof(out)));
    CHECK_STR(out, "%zz");
    CHECK(!dk_url_decode("%ff%fe", out, sizeof(out)));
    CHECK_STR(out, "%ff%fe");
    // Cut at a character boundary: 2 CJK characters need 7 bytes.
    char small[6];
    CHECK(dk_url_decode("%e5%ae%a2%e5%bb%b3", small, sizeof(small)));
    CHECK_STR(small, "\xe5\xae\xa2");

    char q[64] = "";
    CHECK(dk_url_encode_append(q, sizeof(q), "a b/\xe5\xae\xa2-_.!~*'()"));
    CHECK_STR(q, "a%20b%2F%E5%AE%A2-_.!~*'()");
    char tiny[4] = "";
    CHECK(!dk_url_encode_append(tiny, sizeof(tiny), "a b"));
    CHECK_STR(tiny, "");

    char query[64] = "";
    CHECK(dk_query_append(query, sizeof(query), "pass", "p&w=d"));
    CHECK(dk_query_append(query, sizeof(query), "lpw", ""));
    CHECK_STR(query, "pass=p%26w%3Dd&lpw=");

    CHECK(dk_utf8_valid("abc\xe5\xae\xa2", 6));
    CHECK(!dk_utf8_valid("\xe5\xae", 2));
    CHECK(!dk_utf8_valid("\xc0\x80", 2)); // overlong
    char cut[4];
    dk_utf8_copy(cut, sizeof(cut), "a\xe5\xae\xa2");
    CHECK_STR(cut, "a");
}

static void test_json(void)
{
    const char *text = " {\"a\": 1, \"s\":\"x\\/y\\u00e9\\ud83d\\ude00\", \"arr\":[1, {\"k\":\"]\"}, [2,3]], \"n\":-12,"
                       " \"o\":{\"deep\":{\"x\":true}}} trailing";
    dj_t root, v, it;
    CHECK(dj_root(text, strlen(text), &root));
    CHECK(dj_is_obj(root));
    CHECK(dj_get(root, "a", &v));
    long n = 0;
    CHECK(dj_long(v, &n));
    CHECK_INT(n, 1);
    CHECK(dj_get(root, "n", &v) && dj_long(v, &n));
    CHECK_INT(n, -12);
    CHECK(dj_get(root, "s", &v));
    char buf[32];
    CHECK_INT(dj_str(v, buf, sizeof(buf)), 9);
    CHECK_STR(buf, "x/y\xc3\xa9\xf0\x9f\x98\x80");
    CHECK(dj_str_eq(v, "x/y\xc3\xa9\xf0\x9f\x98\x80"));
    CHECK(!dj_str_eq(v, "x/y"));
    // Cut before the 4-byte character, never inside it.
    char small[7];
    CHECK_INT(dj_str(v, small, sizeof(small)), 9);
    CHECK_STR(small, "x/y\xc3\xa9");

    CHECK(dj_get(root, "arr", &v) && dj_is_arr(v));
    int count = 0;
    it.p = NULL;
    while (dj_next(v, &it)) {
        count++;
        if (count == 2) {
            dj_t k;
            CHECK(dj_get(it, "k", &k) && dj_str_eq(k, "]"));
        }
    }
    CHECK_INT(count, 3);
    dj_t deep, x;
    CHECK(dj_get(root, "o", &deep) && dj_get(deep, "deep", &deep) && dj_get(deep, "x", &x));
    CHECK(x.n == 4 && memcmp(x.p, "true", 4) == 0);
    CHECK(!dj_get(root, "missing", &v));
    CHECK(!dj_long(x, &n));

    // Cut-off input finds what is complete and fails cleanly on the rest.
    const char *cut = "{\"a\":1,\"b\":[1,2";
    CHECK(!dj_root(cut, strlen(cut), &root));
    dj_t partial = {cut, strlen(cut)};
    CHECK(dj_get(partial, "a", &v));
    CHECK(!dj_get(partial, "b", &v));

    dj_t empty_arr;
    CHECK(dj_root("[]", 2, &empty_arr));
    it.p = NULL;
    CHECK(!dj_next(empty_arr, &it));
    CHECK(!dj_root("", 0, &root));
    CHECK(!dj_root("   ", 3, &root));
}

int main(void)
{
    test_kv();
    test_num();
    test_url();
    test_json();
    return check_done();
}
