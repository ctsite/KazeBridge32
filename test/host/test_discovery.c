// SPDX-License-Identifier: GPL-3.0-or-later
//
// What a search finds while the person signs out or chooses another region
// (kb_discovery.c): the real code, with made-up integrations. The search
// runs when the test says so, and the page acts from inside it.

#include <stdlib.h>

#include "check.h"
#include "kb_core_priv.h"
#include "kb_settings.h"

int64_t stub_now_us = 1;
int stub_locked;
kb_core_t g_core;

static void (*task_fn)(void *);
static void *task_arg;

int stub_task_create(void (*fn)(void *), void *arg)
{
    CHECK(!task_fn);
    task_fn = fn;
    task_arg = arg;
    return pdPASS;
}

void stub_unlocked(void)
{
}

static void run_task(void)
{
    void (*fn)(void *) = task_fn;
    task_fn = NULL;
    CHECK(fn != NULL);
    if (fn) {
        fn(task_arg);
    }
    CHECK(!task_fn);
    CHECK_INT(stub_locked, 0);
}

// ---- kb_core ---------------------------------------------------------------

void core_emit(kb_event_t ev, const char *unit_id)
{
    (void)ev, (void)unit_id;
    CHECK_INT(stub_locked, 0);
}

const kb_integration_t *kb_core_integration_find(const char *id)
{
    int i = core_integ_index(id);
    return i >= 0 ? g_core.integ[i] : NULL;
}

int core_integ_index(const char *id)
{
    for (int i = 0; i < g_core.n_integ; i++) {
        if (!strcmp(g_core.integ[i]->id, id)) {
            return i;
        }
    }
    return -1;
}

kb_unit_t *core_find_unit(const char *id)
{
    (void)id;
    return NULL;
}

// Adding a unit and checking a key aren't what this is about: nothing of
// theirs may run.
#define NEVER(type, name, args)                                                                                        \
    type name args                                                                                                     \
    {                                                                                                                  \
        abort();                                                                                                       \
    }
#pragma GCC diagnostic ignored "-Wunused-parameter"
NEVER(esp_err_t, core_run_in_worker, (esp_err_t (*fn)(void *), void (*drop)(void *), void *arg, uint32_t stack,
                                      uint32_t timeout_ms, bool *abandoned))
NEVER(esp_err_t, core_start_unit, (kb_unit_t *u))
NEVER(void, core_unit_brand, (kb_unit_t *u))
NEVER(void, core_unit_undo_add, (kb_unit_t *u))
NEVER(bool, core_unit_fits, (const kb_integration_t *in, const cJSON *cfg, int units_after))
NEVER(kb_unit_t *, core_unit_from_doc, (const char *key, cJSON *doc))
NEVER(kb_account_state_t, kb_core_account_state, (const char *integration, char *err, size_t err_len))
NEVER(int, kb_core_integration_units, (const char *integration))
NEVER(bool, kb_core_tls_keep_fits, (const char *integration))
NEVER(void, kb_core_make_mqtt_slug, (const char *integration, const char *brand, const char *local_id, const char *name,
                                     char *out, size_t len))
NEVER(bool, kb_settings_exists, (const char *key))
NEVER(cJSON *, kb_settings_load_obj, (const char *key))
NEVER(esp_err_t, kb_settings_save, (const char *key, const cJSON *doc))
NEVER(esp_err_t, kb_settings_erase, (const char *key))

// ---- Two brands ------------------------------------------------------------

static int searches;
static void (*during)(void);             // after the first device of the first brand

static void found(const char *id, kb_found_cb cb, void *ctx)
{
    kb_candidate_t c = {.kind = KB_KIND_FAN, .status = KB_CAND_READY, .cfg = cJSON_CreateObject()};
    snprintf(c.id, sizeof(c.id), "%s", id);
    cb(&c, ctx);
}

static esp_err_t discover_one(uint32_t ms, kb_found_cb cb, void *ctx)
{
    (void)ms;
    char id[16];
    searches++;
    snprintf(id, sizeof(id), "one:%da", searches);
    found(id, cb, ctx);
    if (during) {
        void (*f)(void) = during;
        during = NULL;
        f();
    }
    snprintf(id, sizeof(id), "one:%db", searches);
    found(id, cb, ctx);
    return ESP_OK;
}

static esp_err_t discover_two(uint32_t ms, kb_found_cb cb, void *ctx)
{
    (void)ms;
    found("two:1", cb, ctx);
    return ESP_OK;
}

static const kb_integration_t ONE = {.id = "one", .brand = "One", .discover = discover_one};
static const kb_integration_t TWO = {.id = "two", .brand = "Two", .discover = discover_two};

// What the page lists now, in order.
static void listed(const char *want)
{
    cJSON *o = kb_core_candidates_json();
    char got[200] = "";
    const cJSON *c;
    cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(o, "candidates")) {
        strcat(got, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "id")));
        strcat(got, " ");
    }
    CHECK_STR(got, want);
    cJSON_Delete(o);
}

static void signs_out(void)
{
    listed("one:1a ");
    core_discovery_forget("one");
    listed("");
}

static void region_changes(void)
{
    CHECK_INT(kb_core_discover_integration("one"), ESP_OK);
    listed("");                          // the old region's are gone at once
}

static void signs_out_and_in(void)
{
    core_discovery_forget("one");
    CHECK_INT(kb_core_discover_integration("one"), ESP_OK);
}

static void other_signs_out(void)
{
    core_discovery_forget("two");
}

static void search(void (*f)(void))
{
    searches = 0;
    during = f;
    CHECK_INT(kb_core_discover_start(), ESP_OK);
    run_task();
    CHECK(!kb_core_discover_running());
}

int main(void)
{
    g_core.integ[0] = &ONE;
    g_core.integ[1] = &TWO;
    g_core.n_integ = 2;
    search(NULL);
    listed("one:1a one:1b two:1 ");
    // Signed out in the middle of the search: what it still finds isn't
    // listed, and the next search's is.
    search(signs_out);
    CHECK_INT(searches, 1);
    listed("two:1 ");
    search(NULL);
    listed("one:1a one:1b two:1 ");
    // Another region, or another account: searched once more, and only that
    // search counts.
    search(region_changes);
    CHECK_INT(searches, 2);
    listed("one:2a one:2b two:1 ");
    search(signs_out_and_in);
    CHECK_INT(searches, 2);
    listed("one:2a one:2b two:1 ");
    // Another brand's sign-out changes nothing for this one.
    search(other_signs_out);
    listed("one:1a one:1b two:1 ");
    return check_done();
}
