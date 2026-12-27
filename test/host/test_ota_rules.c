// SPDX-License-Identifier: GPL-3.0-or-later

#include "check.h"
#include "kb_ota_rules.h"

static void test_channel(void)
{
    // Nothing stored, or a version that never offered a choice: Stable.
    CHECK_STR(otar_channel(NULL, false), "stable");
    CHECK_STR(otar_channel("", true), "stable");
    CHECK_STR(otar_channel("stable", true), "stable");
    // Beta only where the build offers it; the stored choice stays as is.
    CHECK_STR(otar_channel("beta", true), "beta");
    CHECK_STR(otar_channel("beta", false), "stable");
    // A channel a later version adds reads Stable here.
    CHECK_STR(otar_channel("nightly", true), "stable");

    CHECK(otar_channel_offered("stable", false));
    CHECK(otar_channel_offered("beta", true));
    CHECK(!otar_channel_offered("beta", false));
    CHECK(!otar_channel_offered("Beta", true));
    CHECK(!otar_channel_offered("", true));
    CHECK(!otar_channel_offered(NULL, true));
}

static void test_source_name(void)
{
    char out[96];
    otar_source_name("https://kazebridge32.ctsite.cc/firmware/release.json", out, sizeof(out));
    CHECK_STR(out, "kazebridge32.ctsite.cc/firmware");
    otar_source_name("https://kazebridge32.ctsite.cc/firmware/beta.json", out, sizeof(out));
    CHECK_STR(out, "kazebridge32.ctsite.cc/firmware");
    otar_source_name("https://github.com/ctsite/KazeBridge32/releases/latest/download/release.json", out, sizeof(out));
    CHECK_STR(out, "github.com/ctsite/KazeBridge32");
    otar_source_name("https://api.github.com/repos/someone/fork/releases/latest", out, sizeof(out));
    CHECK_STR(out, "github.com/someone/fork");
    // A path with no file name is kept whole.
    otar_source_name("https://git.example/api/v1/repos/a/b/releases/latest", out, sizeof(out));
    CHECK_STR(out, "git.example/api/v1/repos/a/b/releases/latest");
    otar_source_name("http://192.168.1.5:8080/kb/latest.json?x=1.2", out, sizeof(out));
    CHECK_STR(out, "192.168.1.5:8080/kb");
    otar_source_name("https://ota.example/release.json", out, sizeof(out));
    CHECK_STR(out, "ota.example");
    otar_source_name("https://ota.example/", out, sizeof(out));
    CHECK_STR(out, "ota.example");
    otar_source_name("https://ota.example", out, sizeof(out));
    CHECK_STR(out, "ota.example");
    char small[8];
    otar_source_name("https://kazebridge32.ctsite.cc/firmware/release.json", small, sizeof(small));
    CHECK_STR(small, "kazebri");
}

static void test_next_record(void)
{
    uint32_t seq = 0;
    // Nothing recorded yet, as after a first install: ota_0 runs.
    CHECK_INT(otar_next_record(-1, 0, 1, 2, &seq), 0);
    CHECK_INT(seq, 2);
    // The other slot goes into the other record, one further on.
    CHECK_INT(otar_next_record(0, 5, 1, 2, &seq), 1);
    CHECK_INT(seq, 6);
    CHECK_INT(otar_next_record(1, 6, 0, 2, &seq), 0);
    CHECK_INT(seq, 7);
    // Chosen already: the same record again, never the running version's.
    CHECK_INT(otar_next_record(1, 6, 1, 2, &seq), 1);
    CHECK_INT(seq, 6);
}

static void test_offer(void)
{
    CHECK_INT(otar_offer(true, false, true), OTAR_UPDATE);
    CHECK_INT(otar_offer(false, false, true), OTAR_NONE);
    // An own build, on the project's channel: back to it at any time.
    CHECK_INT(otar_offer(false, true, true), OTAR_BACK);
    CHECK_INT(otar_offer(true, true, true), OTAR_UPDATE);
    // On somebody's own server the usual rule holds.
    CHECK_INT(otar_offer(false, true, false), OTAR_NONE);
}

static void test_look_in(void)
{
    CHECK_INT(otar_look_in(600, -1, true), 0);
    CHECK_INT(otar_look_in(600, -1, false), OTAR_LOOK_LATER);
    // An answer counts for a day, also one that somebody's page asked for.
    CHECK_INT(otar_look_in(4200, 600, true), OTAR_LOOK_EVERY - 3600);
    CHECK_INT(otar_look_in(600 + OTAR_LOOK_EVERY - 1, 600, false), 1);
    CHECK_INT(otar_look_in(600 + OTAR_LOOK_EVERY, 600, true), 0);
    CHECK_INT(otar_look_in(600 + OTAR_LOOK_EVERY, 600, false), OTAR_LOOK_LATER);
}

static void test_signed_only(void)
{
    CHECK(otar_signed_only(-1, true));   // nobody chose: on
    CHECK(!otar_signed_only(-1, false)); // a build with a server of its own: off
    // A choice holds, whatever build comes next.
    CHECK(!otar_signed_only(1, true));
    CHECK(!otar_signed_only(1, false));
    CHECK(otar_signed_only(0, true));
    CHECK(otar_signed_only(0, false));
}

int main(void)
{
    test_channel();
    test_source_name();
    test_next_record();
    test_offer();
    test_look_in();
    test_signed_only();
    return check_done();
}
