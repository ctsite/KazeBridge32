// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_crypto.h: base64 (RFC 4648 section 10), PBKDF2-HMAC-SHA256 (RFC 7914
// section 11, and the admin password's own parameters), HMAC-SHA256
// (RFC 4231 cases 2 and 6) and AES-CBC (NIST SP 800-38A F.2.1 and F.2.5).

#include <stdio.h>
#include <string.h>

#include "check.h"
#include "kb_crypto.h"

static void hex(const uint8_t *p, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(out + 2 * i, "%02x", p[i]);
    }
}

static void unhex(const char *s, uint8_t *out)
{
    for (size_t i = 0; s[2 * i]; i++) {
        unsigned v;
        sscanf(s + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

static void test_base64(void)
{
    static const char *plain[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    static const char *coded[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    for (int i = 0; i < 7; i++) {
        char text[16];
        CHECK(kb_base64_encode(text, sizeof(text), plain[i], strlen(plain[i])));
        CHECK_STR(text, coded[i]);
        CHECK_INT((int)kb_base64_len(strlen(plain[i])), (int)strlen(coded[i]));
        uint8_t back[16];
        size_t n = 99;
        CHECK(kb_base64_decode(back, sizeof(back), &n, coded[i], strlen(coded[i])));
        CHECK_INT((int)n, (int)strlen(plain[i]));
        CHECK(memcmp(back, plain[i], n) == 0);
    }
    char small[8];
    CHECK(!kb_base64_encode(small, sizeof(small), "foobar", 6)); // 8 characters and the NUL
    uint8_t out[8];
    size_t n = 0;
    CHECK(kb_base64_decode(out, sizeof(out), &n, "Zm9v\r\nYmFy", 10)); // line breaks are skipped
    CHECK_INT((int)n, 6);
    CHECK(!kb_base64_decode(out, sizeof(out), &n, "Zm9v*mFy", 8));
    CHECK(!kb_base64_decode(out, sizeof(out), &n, "Zm9", 3));
    CHECK(!kb_base64_decode(out, sizeof(out), &n, "Zg==Zg==", 8)); // data after the padding
    CHECK(!kb_base64_decode(out, 5, &n, "Zm9vYmFy", 8));
}

static void test_pbkdf2(void)
{
    uint8_t dk[64];
    char text[129];
    CHECK(kb_pbkdf2_sha256("passwd", 6, (const uint8_t *)"salt", 4, 1, dk, 64));
    hex(dk, 64, text);
    CHECK_STR(text, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
                    "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");
    CHECK(kb_pbkdf2_sha256("Password", 8, (const uint8_t *)"NaCl", 4, 80000, dk, 64));
    hex(dk, 64, text);
    CHECK_STR(text, "4ddcd8f60b98be21830cee5ef22701f9641a4418d04c0414aeff08876b34ab56"
                    "a1d425a1225833549adb841b51c9b3176a272bdebba1d078478f62b397f33c8d");
    // As the admin password is stored: 10000 rounds, a 16-byte salt, 32 bytes,
    // a UTF-8 password; must equal what earlier versions stored.
    uint8_t salt[16];
    for (int i = 0; i < 16; i++) {
        salt[i] = (uint8_t)i;
    }
    static const char pw[] = "correct horse \xe9\x9b\xbb\xe6\xb1\xa0";
    CHECK(kb_pbkdf2_sha256(pw, strlen(pw), salt, sizeof(salt), 10000, dk, 32));
    hex(dk, 32, text);
    CHECK_STR(text, "93434cc49eb65ceccbf2d32bbd053a382d26a52e8059dba39030113527f40c3a");
    CHECK(!kb_pbkdf2_sha256("p", 1, salt, sizeof(salt), 0, dk, 32));
}

static void test_hmac(void)
{
    uint8_t mac[32], key[131];
    char text[65];
    static const char msg[] = "what do ya want for nothing?";
    CHECK(kb_hmac_sha256((const uint8_t *)"Jefe", 4, msg, strlen(msg), mac));
    hex(mac, 32, text);
    CHECK_STR(text, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    memset(key, 0xaa, sizeof(key));
    static const char big[] = "Test Using Larger Than Block-Size Key - Hash Key First";
    kb_hmac_t *h = kb_hmac_sha256_new(key, sizeof(key));
    CHECK(kb_hmac_sha256_run(h, big, strlen(big), mac));
    hex(mac, 32, text);
    CHECK_STR(text, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    CHECK(kb_hmac_sha256_run(h, big, strlen(big), mac)); // the same key, again
    hex(mac, 32, text);
    CHECK_STR(text, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
    kb_hmac_sha256_free(h);
}

static void test_aes(void)
{
    uint8_t iv[16], key[32], plain[32], out[32], back[32];
    char text[65];
    unhex("000102030405060708090a0b0c0d0e0f", iv);
    unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51", plain);
    unhex("2b7e151628aed2a6abf7158809cf4f3c", key);
    CHECK(kb_aes_cbc(true, key, 16, iv, plain, 32, out));
    hex(out, 32, text);
    CHECK_STR(text, "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2");
    CHECK(kb_aes_cbc(false, key, 16, iv, out, 32, back));
    CHECK(memcmp(back, plain, 32) == 0);
    unhex("603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4", key);
    CHECK(kb_aes_cbc(true, key, 32, iv, plain, 32, out));
    hex(out, 32, text);
    CHECK_STR(text, "f58c4c04d6e5f1ba779eabfb5f7bfbd69cfc4e967edb808d679f777bc6702c7d");
    CHECK(kb_aes_cbc(false, key, 32, iv, out, 32, back));
    CHECK(memcmp(back, plain, 32) == 0);
    CHECK(!kb_aes_cbc(true, key, 32, iv, plain, 31, out));
    CHECK(!kb_aes_cbc(true, key, 20, iv, plain, 32, out));
}

int main(void)
{
    test_base64();
    test_pbkdf2();
    test_hmac();
    test_aes();
    return check_done();
}
