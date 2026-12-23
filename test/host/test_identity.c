// SPDX-License-Identifier: GPL-3.0-or-later

#include <string.h>

#include "check.h"
#include "kb_identity.h"

static void fw(const char *version, const char *want)
{
    char out[24];
    bool ok = kb_fw_numeric(version, out, sizeof(out));
    CHECK_STR(out, want);
    CHECK(ok == (want[0] != '\0'));
}

static void test_firmware(void)
{
    // As the brands' devices write them.
    fw("3.12.3", "3.12.3");                 // Daikin
    fw("1_14_88", "1.14.88");
    fw("438MPF.00.01.003.0011", "0.1.3");   // Dyson: a name, then four numbers
    fw("ECG2PF.02.04.003.0005", "2.4.3");
    fw("040/132", "40");                    // WF-RAC: the wireless module's, then the MCU's
    fw("?/132", "132");
    fw("35.00", "35.0");                    // Mitsubishi Electric
    fw("00.03.30", "0.3.30");
    fw("V1.5", "1.5");
    fw("v2", "2");
    fw("1.0.3-rc1", "1.0.3");
    fw("1.0-rc1", "1.0");
    fw("6.0.052", "6.0.52");
    fw("20261223", "20261223");
    fw("1.2.3.4.5", "1.2.3");
    fw("1..2", "1");
    fw("1.2.", "1.2");
    // No number to state.
    fw("", "");
    fw(NULL, "");
    fw("?/?", "");
    fw("abc", "");
    fw("v", "");
    fw("1234567890", "");                   // may exceed 32 bits
    fw("1.1234567890.2", "1");
    // Never more than the field holds, and never half a number.
    char small[6];
    CHECK(kb_fw_numeric("12.34.56", small, sizeof(small)));
    CHECK_STR(small, "12.34");
}

static void model(const char *code, const char *protocol, const char *want)
{
    char out[33];
    bool known = kb_model_text(code, protocol, out, sizeof(out));
    CHECK_STR(out, want);
    CHECK(known == (strcmp(code, want) == 0));
}

static void test_model(void)
{
    model("HP04", "Dyson", "HP04");
    model("RA", "DSIOT", "RA");
    model("", "BRP069", "BRP069");
    // HomeKit refuses one character.
    model("7", "WF-RAC", "WF-RAC");
    model("", "", "Unit");
}

static void test_serial(void)
{
    char out[33];
    kb_serial_text("AB1-XX-AAA0001A", "", "dyson:AB1-XX-AAA0001A", out, sizeof(out));
    CHECK_STR(out, "AB1-XX-AAA0001A");
    kb_serial_text("", "00:11:22:aa:bb:cc", "daikin:001122aabbcc", out, sizeof(out));
    CHECK_STR(out, "00:11:22:aa:bb:cc");
    kb_serial_text("", "", "melectw:12345", out, sizeof(out));
    CHECK_STR(out, "12345");
    kb_serial_text("", "", "x:1", out, sizeof(out));
    CHECK_STR(out, "x:1");
    kb_serial_text("0123456789012345678901234567890123456789", "", "x:1", out, sizeof(out));
    CHECK_INT(strlen(out), 32);
}

static void test_cut(void)
{
    char out[6];
    kb_utf8_cut(out, sizeof(out), "abcd\xc3\xa9");
    CHECK_STR(out, "abcd");
    kb_utf8_cut(out, sizeof(out), "abc\xc3\xa9");
    CHECK_STR(out, "abc\xc3\xa9");
}

int main(void)
{
    test_firmware();
    test_model();
    test_serial();
    test_cut();
    return check_done();
}
