// SPDX-License-Identifier: GPL-3.0-or-later
//
// Devices that stay signed in (kb_web_stay.h): what ends them, also in
// versions that don't know them, and that no backup brings one back.

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "kb_settings_doc.h"
#include "kb_web_stay.h"

static const uint8_t *id(int n)
{
    static uint8_t h[32];
    memset(h, n, sizeof(h));
    h[31] = 0xf0;
    return h;
}

// What setting a password writes, in every version: a new salt and hash,
// with the keys it doesn't know kept.
static void set_password(cJSON *admin, const char *salt, const char *hash)
{
    kb_json_set_str(admin, "salt", salt);
    kb_json_set_num(admin, "iter", 10000);
    kb_json_set_str(admin, "hash", hash);
    cJSON_DeleteItemFromObjectCaseSensitive(admin, "declined");
}

static int count(const cJSON *admin)
{
    stay_t s;
    stay_read(admin, &s);
    return s.n;
}

static bool in(const cJSON *admin, int n)
{
    stay_t s;
    stay_read(admin, &s);
    return stay_has(&s, id(n));
}

// Through the text that is stored, as a restart does.
static cJSON *stored(cJSON *admin)
{
    char *text = cJSON_PrintUnformatted(admin);
    cJSON_Delete(admin);
    cJSON *again = cJSON_Parse(text);
    free(text);
    return again;
}

static void test_come_and_go(void)
{
    cJSON *a = cJSON_CreateObject();
    CHECK(!stay_add(a, id(1))); // no password, nothing to stay signed in to
    CHECK_INT(count(NULL), 0);
    set_password(a, "aa", "11");
    CHECK_INT(count(a), 0);
    CHECK(stay_add(a, id(1)));
    CHECK(stay_add(a, id(2)));
    a = stored(a);
    CHECK_INT(count(a), 2);
    CHECK(in(a, 1) && in(a, 2) && !in(a, 3));
    CHECK(stay_drop(a, id(1)));
    CHECK(!stay_drop(a, id(1)));
    CHECK(!in(a, 1) && in(a, 2));
    CHECK(stay_drop(a, id(2)));
    CHECK(cJSON_GetObjectItemCaseSensitive(a, "stay") == NULL);
    CHECK(!stay_clear(a));

    // The oldest makes room, and the last can be taken out of a full list.
    for (int i = 1; i <= STAY_MAX + 1; i++) {
        CHECK(stay_add(a, id(i)));
    }
    a = stored(a);
    CHECK_INT(count(a), STAY_MAX);
    CHECK(!in(a, 1) && in(a, 2) && in(a, STAY_MAX + 1));
    CHECK(stay_drop(a, id(STAY_MAX + 1)));
    CHECK_INT(count(a), STAY_MAX - 1);
    CHECK(stay_clear(a));
    CHECK_INT(count(a), 0);
    CHECK_STR(kb_json_str(a, "hash", ""), "11");
    cJSON_Delete(a);
}

// An older version keeps "stay" and knows nothing of it. A password it
// removed or replaced ends the devices all the same.
static void test_older_version_changed_the_password(void)
{
    cJSON *a = cJSON_CreateObject();
    set_password(a, "aa", "11");
    CHECK(stay_add(a, id(1)));
    cJSON_DeleteItemFromObjectCaseSensitive(a, "hash"); // removed there
    cJSON_DeleteItemFromObjectCaseSensitive(a, "salt");
    kb_json_set_bool(a, "declined", true);
    a = stored(a);
    CHECK_INT(count(a), 0);
    set_password(a, "bb", "22"); // and set again
    a = stored(a);
    CHECK_INT(count(a), 0);
    CHECK(!in(a, 1));
    // The next device starts a new list instead of reviving the old one.
    CHECK(stay_add(a, id(2)));
    CHECK_INT(count(a), 1);
    CHECK(!in(a, 1) && in(a, 2));
    cJSON_Delete(a);

    // Going back and forth without a new password signs nobody out.
    a = cJSON_CreateObject();
    set_password(a, "aa", "11");
    CHECK(stay_add(a, id(1)));
    a = stored(stored(a));
    CHECK(in(a, 1));
    cJSON_Delete(a);
}

static void test_damaged(void)
{
    static const char *const docs[] = {
        "{\"salt\":\"aa\",\"hash\":\"11\",\"stay\":7}",
        "{\"salt\":\"aa\",\"hash\":\"11\",\"stay\":{\"of\":\"aa\",\"h\":\"x\"}}",
        "{\"salt\":\"aa\",\"hash\":\"11\",\"stay\":{\"of\":\"aa\",\"h\":[1,null,\"00\",{}]}}",
        "{\"salt\":\"aa\",\"hash\":\"11\",\"stay\":{\"h\":[]}}",
        "{\"stay\":{\"of\":\"\",\"h\":[\"0000000000000000000000000000000000000000000000000000000000000000\"]}}",
    };
    for (size_t i = 0; i < sizeof(docs) / sizeof(docs[0]); i++) {
        cJSON *a = cJSON_Parse(docs[i]);
        CHECK(a != NULL);
        CHECK_INT(count(a), 0);
        cJSON_Delete(a);
    }
}

static void test_backups(void)
{
    cJSON *a = cJSON_CreateObject();
    set_password(a, "aa", "11");
    CHECK(stay_add(a, id(1)));
    char *text = cJSON_PrintUnformatted(a);
    cJSON *texts = cJSON_CreateObject();
    cJSON_AddStringToObject(texts, "admin", text);
    cJSON *b = kb_backup_build("0A1B", "1.0.4", 0, texts);
    const cJSON *admin = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(b, "docs"), "admin");
    CHECK(cJSON_GetObjectItemCaseSensitive(admin, "stay") == NULL);
    CHECK_STR(kb_json_str(admin, "hash", ""), "11");
    cJSON_Delete(b);
    cJSON_Delete(texts);

    // A file an older version wrote has it.
    char file[512];
    snprintf(file, sizeof(file), "{\"kazebridge32_backup\":1,\"docs\":{\"admin\":%s}}", text);
    b = kb_backup_parse(file, strlen(file));
    CHECK(b != NULL);
    admin = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(b, "docs"), "admin");
    CHECK(cJSON_GetObjectItemCaseSensitive(admin, "stay") == NULL);
    CHECK_STR(kb_json_str(admin, "hash", ""), "11");
    cJSON_Delete(b);
    free(text);
    cJSON_Delete(a);
}

int main(void)
{
    test_come_and_go();
    test_older_version_changed_the_password();
    test_damaged();
    test_backups();
    return check_done();
}
