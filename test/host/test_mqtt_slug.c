// SPDX-License-Identifier: GPL-3.0-or-later

#include "check.h"
#include "kb_core.h"

static const char *slug(const char *integ, const char *brand, const char *local, const char *name)
{
    static char out[33];
    kb_core_make_mqtt_slug(integ, brand, local, name, out, sizeof(out));
    return out;
}

static void test_names(void)
{
    CHECK_STR(slug("daikin", "Daikin", "001122aabbcc", "Living Room"), "living_room");
    CHECK_STR(slug("daikin", "Daikin", "001122aabbcc", "  Kids' Room 2 "), "kids_room_2");
    // Too little ASCII, as with most names in Chinese or Japanese.
    CHECK_STR(slug("daikin", "Daikin", "001122aabbcc", "\xe5\xae\xa2\xe5\xbb\xb3"), "daikin_aabbcc");
    CHECK_STR(slug("daikin", "Daikin", "001122aabbcc", "AC \xe5\xae\xa2\xe5\xbb\xb3"), "daikin_aabbcc");
    CHECK_STR(slug("daikin", "Daikin", "001122aabbcc", ""), "daikin_aabbcc");
}

static void test_brand_only(void)
{
    // No ASCII but the brand's name: two such units would differ only by
    // "_2", so the end of the serial tells them apart.
    CHECK_STR(slug("dyson", "Dyson", "AB1-XX-AAA0001A", "Dyson\xe5\x86\xb7\xe6\x9a\x96\xe6\x89\x87"), "dyson_a0001a");
    CHECK_STR(slug("dyson", "Dyson", "AB2-XX-AAA0002A", "Dyson\xe9\xa2\xa8\xe6\x89\x87"), "dyson_a0002a");
    CHECK_STR(slug("dyson", "Dyson", "AB2-XX-AAA0002A", "DYSON"), "dyson_a0002a");
    // The brand's name as the integration doesn't spell it.
    CHECK_STR(slug("mhi", "Mitsubishi Heavy Industries", "0123456789ab", "Mitsubishi Heavy Industries"),
              "mhi_6789ab");
    CHECK_STR(slug("mhi", "Mitsubishi Heavy Industries", "0123456789ab", "MHI \xe5\xae\xa2\xe5\xbb\xb3"), "mhi_6789ab");
    // More than the brand stays a name.
    CHECK_STR(slug("dyson", "Dyson", "AB2-XX-AAA0002A", "Dyson Bedroom"), "dyson_bedroom");
    CHECK_STR(slug("dyson", "Dyson", "AB2-XX-AAA0002A", "Dyson 2"), "dyson_2");
    // Without a brand, the integration alone.
    CHECK_STR(slug("dyson", NULL, "AB2-XX-AAA0002A", "Dyson"), "dyson_a0002a");
}

int main(void)
{
    test_names();
    test_brand_only();
    return check_done();
}
