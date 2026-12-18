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

int main(void)
{
    test_channel();
    test_source_name();
    return check_done();
}
