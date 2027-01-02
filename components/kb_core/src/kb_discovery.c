// SPDX-License-Identifier: GPL-3.0-or-later
//
// Discovery: every integration scans at once, each in its own short-lived
// task, and reports candidates. Candidates become units when added. Also
// credentials for candidates and probing one address. After an account
// sign-in, that integration alone looks again, so its devices join the
// list without the others' being searched (and their keys checked) again.

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "kb_core_priv.h"
#include "kb_identity.h"
#include "kb_settings.h"

static const char *TAG = "poll";

#define MAX_CANDIDATES 32
#define CANDIDATE_STEP 4            // the list grows this many at a time
#define CANDIDATES_KEPT_US (15LL * 60 * 1000000) // freed this long after a discovery ends, or anyone read them
#define DISCOVER_TIMEOUT_MS 8000
#define DISCOVER_STACK 8192

static struct {
    kb_candidate_t *items;
    int n;
    int cap;
    esp_timer_handle_t forget;      // frees the list a while after discovery
    bool running;
    int tasks;
    bool runner;                    // the task that searches integrations in turn
    // By integration index: being searched, waiting its turn (or wanted
    // once more after the search running now), and the last search failed.
    uint32_t busy, wanted, failed;
    uint32_t stale;                 // what the search running now still finds no longer counts
    bool has_probe;
    char probe_integ[16];
    char probe_address[64];
    char probe_result[12];
    const char *probe_error;        // why, when the result is "failed"
} d;

void core_discovery_init(void)
{
}

static void free_candidates(void)
{
    for (int i = 0; i < d.n; i++) {
        cJSON_Delete(d.items[i].cfg);
    }
    free(d.items);
    d.items = NULL;
    d.n = 0;
    d.cap = 0;
}

// Candidates are only wanted while someone is adding units: the list goes
// a while after the last discovery ended and no page has read it since,
// and the next one finds them again.
static void forget_candidates(void *arg)
{
    (void)arg;
    core_lock();
    if (!d.running && d.n) {
        ESP_LOGI(TAG, "Discovery results dropped after 15 minutes");
        free_candidates();
    }
    core_unlock();
}

static void forget_later(void)
{
    if (!d.forget) {
        const esp_timer_create_args_t t = {.callback = forget_candidates, .name = "kb_disc"};
        if (esp_timer_create(&t, &d.forget) != ESP_OK) {
            return;
        }
    }
    esp_timer_stop(d.forget);
    esp_timer_start_once(d.forget, CANDIDATES_KEPT_US);
}

// With the lock held: drop the candidates of one integration.
static void drop_integration(const char *integration)
{
    int w = 0;
    size_t n = strlen(integration);
    for (int r = 0; r < d.n; r++) {
        kb_candidate_t *c = &d.items[r];
        if (strncmp(c->id, integration, n) == 0 && c->id[n] == ':') {
            cJSON_Delete(c->cfg);
        } else {
            d.items[w++] = *c;
        }
    }
    d.n = w;
    if (!w) {
        free_candidates(); // the array too: the timer only looks at lists with something in them
    }
}

void core_discovery_forget(const char *integration)
{
    int i = core_integ_index(integration);
    core_lock();
    drop_integration(integration);
    d.stale |= i >= 0 ? d.busy & (1u << i) : 0;
    core_unlock();
    core_emit(KB_EV_DISCOVERY, NULL);
}

static kb_candidate_t *find_candidate(const char *id)
{
    for (int i = 0; i < d.n; i++) {
        if (strcmp(d.items[i].id, id) == 0) {
            return &d.items[i];
        }
    }
    return NULL;
}

static const kb_integration_t *integration_of(const char *id)
{
    char integ[16];
    const char *colon = strchr(id, ':');
    if (!colon || (size_t)(colon - id) >= sizeof(integ)) {
        return NULL;
    }
    memcpy(integ, id, (size_t)(colon - id));
    integ[colon - id] = '\0';
    return kb_core_integration_find(integ);
}

static kb_listing_t candidate_listing(const kb_candidate_t *c, const kb_integration_t *in)
{
    return (kb_listing_t){.mac = c->mac, .ip = c->ip, .yields = in->yields, .cloud = c->cloud,
                          .works = c->status == KB_CAND_READY || c->credential_ok,
                          .unusable = c->status == KB_CAND_UNSUPPORTED,
                          .kept = c->asked || core_find_unit(c->id) != NULL};
}

// With the lock held: the integration that lists this candidate's device in
// its place (kb_listed_by), or NULL.
static const kb_integration_t *listed_by(const kb_candidate_t *c)
{
    const kb_integration_t *in = integration_of(c->id);
    if (!in || (!in->yields && c->status != KB_CAND_UNSUPPORTED)) {
        return NULL;
    }
    kb_listing_t own = candidate_listing(c, in);
    for (int i = 0; i < g_core.n_units; i++) {
        const kb_unit_t *u = g_core.units[i];
        const kb_unit_info_t *f = &u->info;
        if (!u->integ || u->integ == in) {
            continue; // of one integration, two at one address are two parts of a device
        }
        kb_listing_t other = {.mac = f->mac, .ip = f->ip, .yields = u->integ->yields, .cloud = f->cloud,
                              .works = f->supported && !f->unsupported[0] &&
                                       (f->health.state == KB_HEALTH_ONLINE || f->health.state == KB_HEALTH_ERRORS)};
        if (kb_listed_by(&own, &other)) {
            return u->integ;
        }
    }
    for (int i = 0; i < d.n; i++) {
        const kb_integration_t *by = integration_of(d.items[i].id);
        if (!by || by == in) {
            continue;
        }
        kb_listing_t other = candidate_listing(&d.items[i], by);
        if (kb_listed_by(&own, &other)) {
            return by;
        }
    }
    return NULL;
}

static void on_found(kb_candidate_t *c, void *ctx)
{
    (void)ctx;
    if (!c || !c->id[0]) {
        if (c) {
            cJSON_Delete(c->cfg);
        }
        return;
    }
    const kb_integration_t *in = integration_of(c->id);
    int of = in ? core_integ_index(in->id) : -1;
    core_lock();
    if (!c->asked && of >= 0 && (d.stale & d.busy & (1u << of))) {
        // Found with an account that is signed out by now, or in a region
        // the person has left.
        core_unlock();
        cJSON_Delete(c->cfg);
        return;
    }
    kb_candidate_t *slot = find_candidate(c->id);
    if (slot) {
        // A later report replaces the earlier one, but a verified
        // credential stays verified.
        c->asked = c->asked || slot->asked;
        bool ok = slot->credential_ok;
        cJSON *old = slot->cfg;
        if (ok && !c->credential_ok) {
            cJSON_Delete(c->cfg);
            c->cfg = old;
            c->credential_ok = true;
            c->status = KB_CAND_READY;
        } else {
            cJSON_Delete(old);
        }
        *slot = *c;
    } else if (d.n < MAX_CANDIDATES) {
        if (d.n == d.cap) {
            // Grown as found: a full list of 32 would hold 9 KB.
            kb_candidate_t *more = realloc(d.items, sizeof(kb_candidate_t) * (size_t)(d.cap + CANDIDATE_STEP));
            if (more) {
                d.items = more;
                d.cap += CANDIDATE_STEP;
            }
        }
        if (d.n < d.cap) {
            d.items[d.n++] = *c;
        } else {
            cJSON_Delete(c->cfg);
        }
    } else {
        cJSON_Delete(c->cfg);
    }
    const kb_integration_t *by = listed_by(c);
    core_unlock();
    ESP_LOGI(TAG, "Found %s \"%s\" %s %s%s%s", c->id, c->name, c->protocol, c->ip, by ? ", listed as " : "",
             by ? by->brand : "");
    core_emit(KB_EV_DISCOVERY, c->id);
}

// At an address a person entered, so it is always listed.
static void on_probed(kb_candidate_t *c, void *ctx)
{
    if (c) {
        c->asked = true;
    }
    on_found(c, ctx);
}

// One task searches the integrations in turn, in their registration order
// (user's decision, 2026-12-19): started together, their tasks and
// handshakes took most of the internal RAM for a moment.
static void discover_task(void *arg)
{
    (void)arg;
    for (;;) {
        core_lock();
        int i = 0;
        while (i < g_core.n_integ && !(d.wanted & (1u << i))) {
            i++;
        }
        if (i >= g_core.n_integ) {
            d.runner = false;
            d.tasks--;
            bool done = d.tasks == 0;
            if (done) {
                d.running = false;
                forget_later();
            }
            core_unlock();
            if (done) {
                ESP_LOGI(TAG, "Discovery finished");
                core_emit(KB_EV_DISCOVERY, NULL);
            }
            break;
        }
        uint32_t bit = 1u << i;
        const kb_integration_t *in = g_core.integ[i];
        d.wanted &= ~bit;
        d.stale &= ~bit;
        d.busy |= bit;
        core_unlock();
        esp_err_t err = in->discover(DISCOVER_TIMEOUT_MS, on_found, (void *)in);
        bool failed = err != ESP_OK && err != ESP_ERR_NOT_FOUND;
        if (failed) {
            ESP_LOGW(TAG, "%s discovery failed: %s", in->brand, esp_err_to_name(err));
        }
        core_lock();
        d.failed = failed ? d.failed | bit : d.failed & ~bit;
        d.busy &= ~bit;
        core_unlock();
        core_emit(KB_EV_DISCOVERY, NULL);
    }
    vTaskDelete(NULL);
}

// With the lock held: make sure the task runs for what is wanted.
static bool runner_start(void)
{
    if (d.runner) {
        return true;
    }
    d.runner = true;
    d.tasks++;
    d.running = true;
    if (xTaskCreate(discover_task, "kb_disc", DISCOVER_STACK, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Discovery: no memory for its task");
        d.runner = false;
        d.tasks--;
        d.failed |= d.wanted;
        d.wanted = 0;
        d.running = d.tasks > 0;
        return false;
    }
    return true;
}

esp_err_t kb_core_discover_start(void)
{
    core_lock();
    if (d.running) {
        core_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    free_candidates();
    d.has_probe = false;
    d.failed = 0;
    d.wanted = 0;
    for (int i = 0; i < g_core.n_integ; i++) {
        if (g_core.integ[i]->discover) {
            d.wanted |= 1u << i;
        }
    }
    if (d.wanted) {
        runner_start();
    }
    core_unlock();
    ESP_LOGI(TAG, "Discovery started");
    core_emit(KB_EV_DISCOVERY, NULL);
    return ESP_OK;
}

esp_err_t kb_core_discover_integration(const char *integration)
{
    int i = core_integ_index(integration);
    const kb_integration_t *in = i >= 0 ? g_core.integ[i] : NULL;
    if (!in || !in->discover) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint32_t bit = 1u << i;
    core_lock();
    if (d.busy & bit) {
        // Its search may have begun before the sign-in, or in another
        // region: once more after it, and without what it finds.
        drop_integration(in->id);
        d.stale |= bit;
        d.wanted |= bit;
        core_unlock();
        core_emit(KB_EV_DISCOVERY, NULL);
        return ESP_OK;
    }
    // What another account of this brand listed goes.
    drop_integration(in->id);
    d.failed &= ~bit;
    d.wanted |= bit;
    bool started = runner_start();
    core_unlock();
    ESP_LOGI(TAG, "%s: looking for the account's devices", in->brand);
    core_emit(KB_EV_DISCOVERY, NULL);
    return started ? ESP_OK : ESP_ERR_NO_MEM;
}

bool kb_core_discover_running(void)
{
    return d.running;
}

typedef struct {
    const kb_integration_t *integ;
    char address[64];
} probe_job_t;

static void probe_task(void *arg)
{
    probe_job_t *job = arg;
    esp_err_t err = job->integ->probe(job->address, DISCOVER_TIMEOUT_MS, on_probed, (void *)job->integ);
    core_lock();
    bool found = err == ESP_OK;
    // Something other than silence at that address is told apart.
    d.probe_error = err == KB_ERR_TLS ? "tls_failed" : err == ESP_ERR_NO_MEM ? "no_memory"
                    : err == ESP_ERR_INVALID_STATE ? "not_ready" : NULL;
    strlcpy(d.probe_result, found ? "found" : d.probe_error ? "failed" : "not_found", sizeof(d.probe_result));
    d.tasks--;
    d.running = d.tasks > 0;
    if (!d.running) {
        forget_later();
    }
    core_unlock();
    ESP_LOGI(TAG, "%s at %s: %s", job->integ->brand, job->address,
             found ? "found" : err == KB_ERR_TLS ? "no secure connection" : err == ESP_ERR_NO_MEM ? "not enough memory"
                                               : err == ESP_ERR_INVALID_STATE ? "not ready yet" : "nothing answered");
    core_emit(KB_EV_DISCOVERY, NULL);
    free(job);
    vTaskDelete(NULL);
}

esp_err_t kb_core_probe_start(const char *integration, const char *address)
{
    const kb_integration_t *in = kb_core_integration_find(integration);
    if (!in || !in->probe || !address || !address[0]) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    core_lock();
    if (d.running) {
        core_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    probe_job_t *job = calloc(1, sizeof(*job));
    if (!job) {
        core_unlock();
        return ESP_ERR_NO_MEM;
    }
    job->integ = in;
    strlcpy(job->address, address, sizeof(job->address));
    d.running = true;
    d.tasks++;
    d.has_probe = true;
    strlcpy(d.probe_integ, in->id, sizeof(d.probe_integ));
    strlcpy(d.probe_address, address, sizeof(d.probe_address));
    strlcpy(d.probe_result, "running", sizeof(d.probe_result));
    core_unlock();
    if (xTaskCreate(probe_task, "kb_probe", DISCOVER_STACK, job, 4, NULL) != pdPASS) {
        core_lock();
        d.tasks--;
        d.running = d.tasks > 0;
        d.probe_error = "no_memory";
        strlcpy(d.probe_result, "failed", sizeof(d.probe_result));
        core_unlock();
        free(job);
        return ESP_ERR_NO_MEM;
    }
    core_emit(KB_EV_DISCOVERY, NULL);
    return ESP_OK;
}

static const char *status_name(kb_cand_status_t s)
{
    switch (s) {
    case KB_CAND_NEEDS_CREDENTIAL:
        return "needs_credential";
    case KB_CAND_UNSUPPORTED:
        return "unsupported";
    default:
        return "ready";
    }
}

static void add_str_or_null(cJSON *o, const char *name, const char *v)
{
    if (v && v[0]) {
        cJSON_AddStringToObject(o, name, v);
    } else {
        cJSON_AddNullToObject(o, name);
    }
}

cJSON *kb_core_candidates_json(void)
{
    cJSON *root = cJSON_CreateObject();
    core_lock();
    cJSON_AddBoolToObject(root, "running", d.running);
    cJSON *arr = cJSON_AddArrayToObject(root, "candidates");
    for (int i = 0; i < d.n; i++) {
        const kb_candidate_t *c = &d.items[i];
        if (listed_by(c)) {
            continue;
        }
        const kb_integration_t *in = integration_of(c->id);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", c->id);
        cJSON_AddStringToObject(o, "integration", in ? in->id : "");
        cJSON_AddStringToObject(o, "brand", in ? in->brand : "");
        cJSON_AddStringToObject(o, "kind", kb_kind_name(c->kind));
        cJSON_AddStringToObject(o, "name", c->name);
        add_str_or_null(o, "product", c->product);
        cJSON_AddStringToObject(o, "protocol", c->protocol);
        add_str_or_null(o, "ip", c->ip);
        cJSON_AddStringToObject(o, "status", c->credential_ok ? "ready" : status_name(c->status));
        // Kept after the credential is accepted, so the page still knows
        // whether it was a key or a password.
        if (c->credential.type != KB_CRED_NONE) {
            cJSON *cr = cJSON_AddObjectToObject(o, "credential");
            cJSON_AddStringToObject(cr, "type", c->credential.type == KB_CRED_DIGITS    ? "digits"
                                                : c->credential.type == KB_CRED_ACCOUNT ? "account"
                                                                                        : "password");
            cJSON_AddNumberToObject(cr, "length", c->credential.length);
        } else {
            cJSON_AddNullToObject(o, "credential");
        }
        cJSON_AddBoolToObject(o, "credential_ok", c->credential_ok);
        add_str_or_null(o, "reason", c->reason);
        cJSON_AddBoolToObject(o, "cloud", c->cloud);
        cJSON_AddBoolToObject(o, "added", core_find_unit(c->id) != NULL);
        cJSON_AddItemToArray(arr, o);
    }
    cJSON *failed = cJSON_AddArrayToObject(root, "failed");
    for (int i = 0; i < g_core.n_integ; i++) {
        if (d.failed & (1u << i)) {
            cJSON_AddItemToArray(failed, cJSON_CreateString(g_core.integ[i]->id));
        }
    }
    if (d.has_probe) {
        cJSON *p = cJSON_AddObjectToObject(root, "probe");
        cJSON_AddStringToObject(p, "integration", d.probe_integ);
        cJSON_AddStringToObject(p, "address", d.probe_address);
        cJSON_AddStringToObject(p, "result", d.probe_result);
        if (d.probe_error && !strcmp(d.probe_result, "failed")) {
            cJSON_AddStringToObject(p, "error", d.probe_error);
        }
    } else {
        cJSON_AddNullToObject(root, "probe");
    }
    // Somebody is looking at the list: a key can take a while to find.
    if (!d.running && d.n) {
        forget_later();
    }
    core_unlock();
    return root;
}

typedef struct {
    const kb_integration_t *integ;
    kb_candidate_t cand;
    char secret[72];
    char err[64];
} cred_job_t;

static void cred_drop(void *arg)
{
    cred_job_t *job = arg;
    cJSON_Delete(job->cand.cfg);
    memset(job->secret, 0, sizeof(job->secret));
    free(job);
}

static esp_err_t cred_work(void *arg)
{
    cred_job_t *job = arg;
    return job->integ->verify_credential(&job->cand, job->secret, job->err, sizeof(job->err));
}

esp_err_t kb_core_candidate_credential(const char *id, const char *secret, char *err, size_t err_len)
{
    core_lock();
    kb_candidate_t *c = find_candidate(id);
    if (!c) {
        core_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    cred_job_t *job = calloc(1, sizeof(*job));
    if (!job) {
        core_unlock();
        return ESP_ERR_NO_MEM;
    }
    const char *colon = strchr(id, ':');
    char integ[16] = {0};
    if (colon && (size_t)(colon - id) < sizeof(integ)) {
        memcpy(integ, id, (size_t)(colon - id));
    }
    job->integ = kb_core_integration_find(integ);
    job->cand = *c;
    job->cand.cfg = c->cfg ? cJSON_Duplicate(c->cfg, true) : cJSON_CreateObject();
    strlcpy(job->secret, secret ? secret : "", sizeof(job->secret));
    core_unlock();
    if (!job->integ || !job->integ->verify_credential) {
        cJSON_Delete(job->cand.cfg);
        free(job);
        return ESP_ERR_NOT_SUPPORTED;
    }

    bool abandoned;
    esp_err_t res = core_run_in_worker(cred_work, cred_drop, job, 10240, 30000, &abandoned);
    if (abandoned) {
        if (err_len) {
            strlcpy(err, "Timeout", err_len);
        }
        return res; // the worker owns the job now
    }
    if (err_len) {
        strlcpy(err, job->err, err_len);
    }
    if (res == ESP_OK) {
        core_lock();
        kb_candidate_t *again = find_candidate(id);
        if (again) {
            cJSON_Delete(again->cfg);
            again->cfg = job->cand.cfg;
            job->cand.cfg = NULL;
            again->credential_ok = true;
            again->status = KB_CAND_READY;
        }
        core_unlock();
        ESP_LOGI(TAG, "%s: credential accepted", id);
        core_emit(KB_EV_DISCOVERY, id);
    } else {
        ESP_LOGW(TAG, "%s: credential %s: %s", id, res == ESP_ERR_INVALID_ARG ? "rejected" : "not checked",
                 job->err[0] ? job->err : esp_err_to_name(res));
    }
    cJSON_Delete(job->cand.cfg);
    memset(job->secret, 0, sizeof(job->secret));
    free(job);
    return res;
}

// The first unit slot key that no document uses, so a document an older
// version can't read is never overwritten.
static bool free_slot(char key[4])
{
    for (int i = 0; i < 100; i++) {
        snprintf(key, 4, "u%02d", i);
        if (!kb_settings_exists(key)) {
            return true;
        }
    }
    return false;
}

static void unique_slug(char *slug, size_t len)
{
    char base[33];
    strlcpy(base, slug, sizeof(base));
    for (int n = 2; n < 100; n++) {
        bool taken = false;
        for (int i = 0; i < g_core.n_units; i++) {
            if (strcmp(g_core.units[i]->info.mqtt, slug) == 0) {
                taken = true;
                break;
            }
        }
        if (!taken) {
            return;
        }
        snprintf(slug, len, "%.28s_%d", base, n);
    }
}

esp_err_t kb_core_add_units(const char *const *ids, int count, int *n_added)
{
    int added = 0;
    if (n_added) {
        *n_added = 0;
    }
    esp_err_t result = ESP_OK;
    core_lock();
    cJSON *plat = kb_settings_load_obj("plat");
    if (!plat) {
        core_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    int next_aid = (int)kb_json_num(plat, "next_aid", 2);
    if (next_aid < 2) {
        next_aid = 2;
    }
    for (int k = 0; k < count; k++) {
        const char *id = ids[k];
        if (core_find_unit(id)) {
            continue;
        }
        kb_candidate_t *c = find_candidate(id);
        if (!c || (c->status != KB_CAND_READY && !c->credential_ok)) {
            result = ESP_ERR_NOT_FOUND;
            continue;
        }
        if (g_core.n_units >= g_core.max_units) {
            result = ESP_ERR_NO_MEM;
            ESP_LOGW(TAG, "Unit limit (%d) reached; %s not added", g_core.max_units, id);
            break;
        }
        char prefix[16] = {0};
        const char *sep = strchr(id, ':');
        if (sep && (size_t)(sep - id) < sizeof(prefix)) {
            memcpy(prefix, id, (size_t)(sep - id));
        }
        int ci = core_integ_index(prefix);
        if (ci >= 0 && g_core.integ[ci]->account && kb_core_account_state(prefix, NULL, 0) == KB_ACCOUNT_NONE &&
            (!g_core.integ[ci]->needs_account || g_core.integ[ci]->needs_account(c->cfg))) {
            // Found through an account that has signed out since. A unit
            // the integration reaches without it (found by address) is fine.
            result = ESP_ERR_NOT_FOUND;
            continue;
        }
        if (ci >= 0 && g_core.integ[ci]->account && g_core.integ[ci]->account->keeps_tls &&
            kb_core_integration_units(prefix) == 0 && !kb_core_tls_keep_fits(prefix)) {
            // Its first unit would keep the account's connection open, and
            // the connections kept already reach the limit.
            result = ESP_ERR_NOT_ALLOWED;
            ESP_LOGW(TAG, "%s not added: the connection limit is reached", id);
            continue;
        }
        if (ci >= 0 && !core_unit_fits(g_core.integ[ci], c->cfg, g_core.n_units + 1)) {
            result = ESP_ERR_NO_MEM;
            ESP_LOGW(TAG, "Not enough memory for another unit; %s not added", id);
            break;
        }
        char key[4];
        if (!free_slot(key)) {
            result = ESP_ERR_NO_MEM;
            break;
        }
        const char *colon = strchr(id, ':');
        char integ[16] = {0};
        if (colon && (size_t)(colon - id) < sizeof(integ)) {
            memcpy(integ, id, (size_t)(colon - id));
        }
        char slug[33];
        int ii = core_integ_index(integ);
        kb_core_make_mqtt_slug(integ, ii >= 0 ? g_core.integ[ii]->brand : NULL, colon ? colon + 1 : id, c->name, slug,
                               sizeof(slug));
        unique_slug(slug, sizeof(slug));

        cJSON *doc = cJSON_CreateObject();
        if (!doc) {
            result = ESP_ERR_NO_MEM;
            break;
        }
        cJSON_AddStringToObject(doc, "id", id);
        cJSON_AddStringToObject(doc, "integ", integ);
        cJSON_AddStringToObject(doc, "kind", kb_kind_name(c->kind));
        cJSON_AddStringToObject(doc, "name", c->name[0] ? c->name : id);
        cJSON_AddNumberToObject(doc, "aid", next_aid++);
        cJSON_AddNumberToObject(doc, "ep", 0);
        cJSON_AddStringToObject(doc, "mqtt", slug);
        cJSON_AddStringToObject(doc, "proto", c->protocol);
        cJSON_AddStringToObject(doc, "ip", c->ip);
        cJSON_AddStringToObject(doc, "mac", c->mac);
        cJSON_AddStringToObject(doc, "fw", c->firmware);
        cJSON_AddStringToObject(doc, "model", c->model);
        if (c->product[0]) {
            cJSON_AddStringToObject(doc, "product", c->product);
        }
        if (c->maker[0]) {
            cJSON_AddStringToObject(doc, "maker", c->maker);
        }
        cJSON_AddBoolToObject(doc, "cloud", c->cloud);
        cJSON_AddItemToObject(doc, "cfg", c->cfg ? cJSON_Duplicate(c->cfg, true) : cJSON_CreateObject());
        if (kb_settings_save(key, doc) != ESP_OK) {
            cJSON_Delete(doc);
            result = ESP_FAIL;
            continue;
        }
        kb_unit_t *u = core_unit_from_doc(key, doc);
        if (!u) {
            // Not kept either, or it would come back at the next start
            // as a unit nobody added.
            kb_settings_erase(key);
            cJSON_Delete(doc);
            result = ESP_ERR_NO_MEM;
            continue;
        }
        int idx = core_integ_index(integ);
        u->integ = idx >= 0 ? g_core.integ[idx] : NULL;
        u->info.supported = u->integ != NULL;
        if (u->integ) {
            core_unit_brand(u);
        }
        g_core.units[g_core.n_units++] = u;
        if (g_core.started && core_start_unit(u) == ESP_ERR_NO_MEM) {
            // It fitted a moment ago, but the unit added before it has
            // begun its first poll. Kept, it would stand there without a
            // task and never answer.
            core_unit_undo_add(u);
            result = ESP_ERR_NO_MEM;
            ESP_LOGW(TAG, "%s not added", id);
            break;
        }
        added++;
        ESP_LOGI(TAG, "Added %s \"%s\" (%s)", id, u->info.name, slug);
    }
    kb_json_set_num(plat, "next_aid", next_aid);
    kb_settings_save("plat", plat);
    cJSON_Delete(plat);
    core_unlock();
    if (added) {
        core_emit(KB_EV_UNITS, NULL);
        core_emit(KB_EV_DISCOVERY, NULL);
    }
    if (n_added) {
        *n_added = added;
    }
    return result;
}
