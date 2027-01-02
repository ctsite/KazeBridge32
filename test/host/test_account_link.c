// SPDX-License-Identifier: GPL-3.0-or-later
//
// Signing in on a service's own page (kb_account_link.c): the real code,
// with a made-up integration. The page can ask, leave and come back at any
// moment, so the test does so from inside the integration, where the task
// waits for the person.

#include <stdlib.h>

#include "check.h"
#include "kb_core_priv.h"
#include "kb_settings.h"

int64_t stub_now_us = 1;
int stub_locked;
kb_core_t g_core;

static void (*task_fn)(void *);
static void *task_arg;
static int tasks;
static bool no_task;

int stub_task_create(void (*fn)(void *), void *arg)
{
    if (no_task) {
        return pdFALSE;
    }
    task_fn = fn;
    task_arg = arg;
    tasks++;
    return pdPASS;
}

static void (*on_unlock)(void);

void stub_unlocked(void)
{
    if (on_unlock) {
        void (*f)(void) = on_unlock;
        on_unlock = NULL;
        f();
    }
}

static void run_task(void)
{
    void (*fn)(void *) = task_fn;
    task_fn = NULL;
    CHECK(fn != NULL);
    if (fn) {
        fn(task_arg);
    }
    CHECK_INT(stub_locked, 0);
}

// ---- What kb_core does around it ------------------------------------------

static cJSON *kept;
static esp_err_t keep_answer;
static int keeps, discovers, asked;
static cJSON *tokens, *had;             // stored: the account's tokens, and the account before
static esp_err_t tokens_answer;
static char order[32];                   // stop (x), tokens (t), none (0), account (a), start (s)
static void (*during)(int call);
static void (*on_event)(void);

esp_err_t core_account_keep(const kb_integration_t *in, cJSON *doc)
{
    (void)in;
    CHECK_INT(stub_locked, 0);
    keeps++;
    strcat(order, "a");
    CHECK(!cJSON_GetObjectItemCaseSensitive(doc, "tokens")); // never in the account's own document
    cJSON_Delete(kept);
    kept = cJSON_Duplicate(doc, true);
    return keep_answer;
}

cJSON *kb_core_account_doc(const char *integration)
{
    CHECK_STR(integration, "one");
    return cJSON_Duplicate(had, true);
}

esp_err_t kb_core_account_tokens_save(const char *integration, const cJSON *t)
{
    CHECK_STR(integration, "one");
    strcat(order, t ? "t" : "0");
    if (t && tokens_answer != ESP_OK) {
        return tokens_answer;
    }
    cJSON_Delete(tokens);
    tokens = cJSON_Duplicate(t, true);
    return ESP_OK;
}

static esp_err_t started(cJSON *doc)
{
    CHECK(doc != NULL);
    strcat(order, "s");
    return ESP_OK;
}

static void stopped(void)
{
    strcat(order, "x");
}

void core_emit(kb_event_t ev, const char *unit_id)
{
    (void)ev;
    (void)unit_id;
    CHECK_INT(stub_locked, 0);
    if (on_event) {
        void (*f)(void) = on_event;
        on_event = NULL;
        f();
    }
}

esp_err_t kb_core_discover_integration(const char *integration)
{
    CHECK_STR(integration, "one");
    discovers++;
    return ESP_OK;
}

static esp_err_t link_work(cJSON *doc, char *err, size_t err_len)
{
    (void)err;
    (void)err_len;
    if (++asked > 10) {
        CHECK(!"asked for ever");        // fails rather than hangs
        return ESP_FAIL;
    }
    char url[32];
    snprintf(url, sizeof(url), "https://example.com/%d", asked);
    kb_core_account_link_page("one", url, 300);
    stub_now_us += 10 * 1000000LL;
    if (during) {
        during(asked);
    }
    if (kb_core_account_link_stopped("one")) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON_AddStringToObject(doc, "user", "someone");
    cJSON_AddNumberToObject(cJSON_AddObjectToObject(doc, "tokens"), "of", asked);
    return ESP_OK;
}

static const kb_account_decl_t s_account = {.user_label = "account", .regions = "TW,CN", .link = true};
static kb_integration_t s_one = {.id = "one", .brand = "One", .account = &s_account, .account_link = link_work,
                                 .account_start = started, .account_stop = stopped};
static kb_integration_t s_two = {.id = "two", .brand = "Two", .account = &s_account, .account_link = link_work};
static const kb_account_decl_t s_password = {.user_label = "email"};
static kb_integration_t s_three = {.id = "three", .brand = "Three", .account = &s_password};

const kb_integration_t *kb_core_integration_find(const char *id)
{
    return !strcmp(id, "one") ? &s_one : !strcmp(id, "two") ? &s_two : !strcmp(id, "three") ? &s_three : NULL;
}

bool kb_core_account_region_ok(const char *integration, const char *region)
{
    (void)integration;
    return !region[0] || !strcmp(region, "TW") || !strcmp(region, "CN");
}

// ---- The page ---------------------------------------------------------------

// Its state now, whose address ends in `page` (0: none).
static void look(kb_link_state_t state, int page)
{
    kb_link_info_t l;
    kb_core_account_link_info("one", &l);
    CHECK_STR(kb_link_state_name(l.state), kb_link_state_name(state));
    char url[32];
    snprintf(url, sizeof(url), "https://example.com/%d", page);
    CHECK(page ? l.url && !strcmp(l.url, url) : !l.url);
    free(l.url);
}

static void begin(const char *region)
{
    tasks = keeps = discovers = asked = 0;
    during = NULL;
    on_event = NULL;
    keep_answer = tokens_answer = ESP_OK;
    order[0] = '\0';
    cJSON_Delete(tokens);
    tokens = NULL;
    s_one.account_link = link_work;
    CHECK_INT(kb_core_account_link_start("one", region), ESP_OK);
    CHECK_INT(tasks, 1);
    look(KB_LINK_OPENING, 0);
}

static void waits(int call)
{
    (void)call;
    look(KB_LINK_WAITING, 1);
    kb_link_info_t l;
    kb_core_account_link_info("one", &l);
    CHECK_INT(l.left_s, 290);
    free(l.url);
    kb_core_account_link_info("two", &l);
    CHECK_INT(l.state, KB_LINK_NONE);
    CHECK_INT(kb_core_account_link_start("two", ""), ESP_ERR_INVALID_STATE);
    kb_core_account_link_stop("two");    // not its own: nothing
}

static void test_signed_in(void)
{
    CHECK_INT(kb_core_account_link_start("none", ""), ESP_ERR_NOT_FOUND);
    CHECK_INT(kb_core_account_link_start("three", ""), ESP_ERR_NOT_FOUND);
    CHECK_INT(kb_core_account_link_start("one", "XX"), ESP_ERR_INVALID_ARG);
    look(KB_LINK_NONE, 0);
    begin("TW");
    during = waits;
    run_task();
    CHECK_INT(keeps, 1);
    CHECK_INT(discovers, 1);
    CHECK_STR(kb_json_str(kept, "user", NULL), "someone");
    CHECK_STR(kb_json_str(kept, "region", NULL), "TW");
    CHECK_STR(kb_json_str(kept, "pass", NULL), "");
    CHECK_STR(order, "ta");
    CHECK(tokens != NULL);
    // A page that comes back now learns that it is done, without a new one.
    CHECK_INT(kb_core_account_link_start("one", "TW"), ESP_OK);
    CHECK_INT(tasks, 1);
    look(KB_LINK_DONE, 0);
    look(KB_LINK_DONE, 0);
    // Once it knows, signing in again is a new one.
    begin("");
    run_task();
    CHECK(!cJSON_GetObjectItemCaseSensitive(kept, "region"));
    look(KB_LINK_DONE, 0);
}

static void changes_region(int call)
{
    (void)call;
    CHECK_INT(kb_core_account_link_start("one", "CN"), ESP_OK);
    look(KB_LINK_WAITING, 1);            // the page that is open stays good
}

static void leaves(int call)
{
    (void)call;
    kb_core_account_link_stop("one");
    look(KB_LINK_NONE, 0);
}

static void leaves_and_returns(int call)
{
    if (call > 1) {
        look(KB_LINK_WAITING, call);
        return;
    }
    leaves(call);
    CHECK_INT(kb_core_account_link_start("one", "CN"), ESP_OK);
}

static esp_err_t stopped_then_opened(cJSON *doc, char *err, size_t err_len)
{
    if (asked) {
        return link_work(doc, err, err_len);
    }
    // It saw that the page was left, and the page is back before the task
    // looks.
    during = leaves;
    esp_err_t e = link_work(doc, err, err_len);
    during = NULL;
    CHECK_INT(kb_core_account_link_start("one", "TW"), ESP_OK);
    return e;
}

static esp_err_t stopped_at_the_end(cJSON *doc, char *err, size_t err_len)
{
    esp_err_t e = link_work(doc, err, err_len);
    kb_core_account_link_stop("one");
    return e;
}

static void test_page_moves(void)
{
    begin("TW");
    during = changes_region;
    run_task();
    CHECK_INT(tasks, 1);
    CHECK_STR(kb_json_str(kept, "region", NULL), "CN");
    look(KB_LINK_DONE, 0);

    begin("TW");
    during = leaves;
    run_task();
    CHECK_INT(keeps + discovers, 0);
    look(KB_LINK_NONE, 0);

    // Left and opened again while the integration hadn't noticed: the same
    // page goes on.
    begin("TW");
    during = leaves_and_returns;
    run_task();
    CHECK_INT(asked, 1);
    CHECK_INT(keeps, 1);
    CHECK_STR(kb_json_str(kept, "region", NULL), "CN");
    look(KB_LINK_DONE, 0);

    // It had noticed: it asks for a new page, in the same task.
    begin("");
    s_one.account_link = stopped_then_opened;
    run_task();
    CHECK_INT(asked, 2);
    CHECK_INT(tasks, 1);
    CHECK_INT(keeps, 1);
    CHECK_STR(kb_json_str(kept, "region", NULL), "TW");
    look(KB_LINK_DONE, 0);

    // Left just when the person had signed in: nothing is kept.
    begin("");
    s_one.account_link = stopped_at_the_end;
    run_task();
    CHECK_INT(keeps + discovers, 0);
    CHECK_STR(order, "");
    look(KB_LINK_NONE, 0);
}

static esp_err_t failure;
static esp_err_t fails(cJSON *doc, char *err, size_t err_len)
{
    (void)doc;
    snprintf(err, err_len, "no luck");
    return failure;
}

static void tries_again(void)
{
    kb_link_info_t l;
    kb_core_account_link_info("one", &l);
    CHECK_INT(l.state, KB_LINK_FAILED);
    CHECK_INT(l.err, failure);
    CHECK_INT(kb_core_account_link_start("one", ""), ESP_OK);
    look(KB_LINK_OPENING, 0);
}

// Looks each time the lock is free, until the page would show the end.
static void tries_again_at_once(void)
{
    kb_link_info_t l;
    kb_core_account_link_info("one", &l);
    free(l.url);
    if (l.state == KB_LINK_FAILED) {
        tries_again();
    } else {
        on_unlock = tries_again_at_once;
    }
}

static void test_failures(void)
{
    static const esp_err_t ERRORS[] = {KB_ACCOUNT_CODE_EXPIRED, KB_ACCOUNT_OTHER, ESP_ERR_TIMEOUT, ESP_ERR_NO_MEM};
    for (size_t i = 0; i < sizeof(ERRORS) / sizeof(ERRORS[0]); i++) {
        begin("");
        s_one.account_link = fails;
        failure = ERRORS[i];
        if (i % 2) {
            on_event = tries_again;      // when the page is told
        } else {
            on_unlock = tries_again_at_once; // when it asks by itself
        }
        run_task();
        CHECK_INT(tasks, 2);
        s_one.account_link = link_work;
        run_task();
        CHECK_INT(keeps, 1);
        look(KB_LINK_DONE, 0);
    }
    begin("");
    keep_answer = ESP_ERR_NO_MEM;
    failure = ESP_ERR_NO_MEM;
    on_unlock = tries_again_at_once;
    run_task();
    CHECK_INT(discovers, 0);
    CHECK_INT(tasks, 2);
    keep_answer = ESP_OK;
    run_task();
    look(KB_LINK_DONE, 0);
    no_task = true;
    CHECK_INT(kb_core_account_link_start("one", ""), ESP_ERR_NO_MEM);
    look(KB_LINK_NONE, 0);
    no_task = false;
    begin("");
    run_task();
    look(KB_LINK_DONE, 0);
}

// Storage full, at either of the two documents.
static void test_not_stored(void)
{
    static const struct {
        bool had, no_tokens;
        const char *order;
    } T[] = {{false, true, "t0"}, {false, false, "ta0"}, {true, true, "xts"}, {true, false, "xtas"}};
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        begin("");
        had = T[i].had ? cJSON_Parse("{\"user\":\"someone\"}") : NULL;
        tokens_answer = T[i].no_tokens ? ESP_ERR_NO_MEM : ESP_OK;
        keep_answer = T[i].no_tokens ? ESP_OK : ESP_ERR_NO_MEM;
        run_task();
        CHECK_STR(order, T[i].order);
        CHECK_INT(discovers, 0);
        CHECK(T[i].had || !tokens);
        kb_link_info_t l;
        kb_core_account_link_info("one", &l);
        CHECK_INT(l.state, KB_LINK_FAILED);
        CHECK_INT(l.err, ESP_ERR_NO_MEM);
        cJSON_Delete(had);
        had = NULL;
    }
    // The same account again: its session ends before the new tokens come.
    begin("");
    had = cJSON_Parse("{\"user\":\"someone\"}");
    run_task();
    CHECK_STR(order, "xta");
    look(KB_LINK_DONE, 0);
    cJSON_Delete(had);
    had = NULL;
}

int main(void)
{
    test_signed_in();
    test_page_moves();
    test_failures();
    test_not_stored();
    cJSON_Delete(kept);
    cJSON_Delete(tokens);
    return check_done();
}
