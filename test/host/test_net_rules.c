// SPDX-License-Identifier: GPL-3.0-or-later

#include "check.h"
#include "kb_net_rules.h"

static uint32_t ip(const char *s)
{
    uint32_t v = 0;
    CHECK(netr_ipv4(s, &v));
    return v;
}

static void test_hostname(void)
{
    char out[NETR_HOST_MAX + 1];
    CHECK(netr_hostname("kazebridge32-7f3a", out));
    CHECK_STR(out, "kazebridge32-7f3a");
    CHECK(netr_hostname("Living-Room2", out));
    CHECK_STR(out, "Living-Room2"); // capitals stay
    CHECK(netr_hostname("a", out));
    CHECK(netr_hostname("Z", out));
    CHECK(!netr_hostname("Living_Room", out));
    CHECK(netr_hostname("abcdefghijabcdefghijabcdefghij12", out)); // 32
    CHECK(!netr_hostname("abcdefghijabcdefghijabcdefghij123", out));
    CHECK(!netr_hostname("", out));
    CHECK(!netr_hostname(NULL, out));
    CHECK(!netr_hostname("-room", out));
    CHECK(!netr_hostname("room-", out));
    CHECK(!netr_hostname("living room", out));
    CHECK(!netr_hostname("room.local", out));
    CHECK(!netr_hostname("\xe5\xae\xa2\xe5\xbb\xb3", out)); // not ASCII
}

static void test_ipv4(void)
{
    uint32_t v;
    CHECK(netr_ipv4("192.0.2.42", &v));
    CHECK_INT(v, 0xC000022A);
    CHECK(netr_ipv4("0.0.0.0", &v));
    CHECK(!netr_ipv4("192.0.2", &v));
    CHECK(!netr_ipv4("192.0.2.256", &v));
    CHECK(!netr_ipv4("192.0.2.1.5", &v));
    CHECK(!netr_ipv4("192.0.2.01x", &v));
    CHECK(!netr_ipv4(" 192.0.2.1", &v));
    CHECK(!netr_ipv4("192..2.1", &v));
    CHECK(!netr_ipv4("1000.0.0.1", &v));
}

static void test_static(void)
{
    uint32_t m24 = ip("255.255.255.0");
    CHECK(netr_static_ok(ip("192.0.2.42"), m24, ip("192.0.2.1"), 0));
    CHECK(netr_static_ok(ip("192.0.2.42"), m24, ip("192.0.2.1"), ip("198.51.100.53")));
    CHECK(netr_static_ok(ip("10.1.200.9"), ip("255.255.0.0"), ip("10.1.0.1"), ip("10.1.0.1")));
    // Gateway off the subnet, network or broadcast addresses.
    CHECK(!netr_static_ok(ip("192.0.2.42"), m24, ip("198.51.100.1"), 0));
    CHECK(!netr_static_ok(ip("192.0.2.0"), m24, ip("192.0.2.1"), 0));
    CHECK(!netr_static_ok(ip("192.0.2.255"), m24, ip("192.0.2.1"), 0));
    CHECK(!netr_static_ok(ip("192.0.2.42"), m24, ip("192.0.2.42"), 0));
    // Masks that aren't contiguous, too wide or too narrow.
    CHECK(!netr_static_ok(ip("192.0.2.42"), ip("255.0.255.0"), ip("192.0.2.1"), 0));
    CHECK(!netr_static_ok(ip("192.0.2.42"), ip("255.255.255.255"), ip("192.0.2.1"), 0));
    CHECK(!netr_static_ok(ip("192.0.2.42"), ip("0.0.0.0"), ip("192.0.2.1"), 0));
    // The setup hotspot's subnet.
    CHECK(!netr_static_ok(ip("192.168.4.20"), m24, ip("192.168.4.1"), 0));
    CHECK(!netr_static_ok(ip("192.0.2.42"), m24, ip("192.0.2.1"), ip("192.168.4.1")));
}

static void test_tz(void)
{
    CHECK(netr_tz_rule("<+08>-8"));
    CHECK(netr_tz_rule("<+01>-1<+02>,M3.5.0,M10.5.0/3"));
    CHECK(netr_tz_rule("<-05>5<-04>,M3.2.0,M11.1.0"));
    CHECK(!netr_tz_rule(""));
    CHECK(!netr_tz_rule("UTC 8"));
    CHECK(!netr_tz_rule("<+08>-8;rm"));
    CHECK(!netr_tz_rule("0123456789012345678901234567890123456789012345678901234567890123"));
    CHECK(netr_tz_name("Europe/Berlin"));
    CHECK(netr_tz_name("America/Argentina/Buenos_Aires"));
    CHECK(netr_tz_name("Etc/GMT+5"));
    CHECK(!netr_tz_name(""));
    CHECK(!netr_tz_name("Europe/Berlin\""));
    CHECK(!netr_tz_name("Asia/Tokyo Time"));
}

int main(void)
{
    test_hostname();
    test_ipv4();
    test_static();
    test_tz();
    return check_done();
}
