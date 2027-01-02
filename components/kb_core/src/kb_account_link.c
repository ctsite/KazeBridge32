// SPDX-License-Identifier: GPL-3.0-or-later
//
// Signing in to an account on the service's own page (kb_account_decl_t's
// `link`). The settings page starts it and opens the address the
// integration gets; a task of its own waits for the person, however long
// they take, because their phone may drop the settings page meanwhile. One
// runs at a time.

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_core_priv.h"
#include "kb_settings.h"

static const char *TAG = "cloud";

// Under core_lock().
static struct {
    const kb_integration_t *integ;
    kb_link_state_t state;
    char region[4];
    char *url;
    int64_t until_us;
    esp_err_t err;
    bool running;            // the task is there
    bool stop;
    bool seen;               // the page has read that it is done
} s;

const char *kb_link_state_name(kb_link_state_t st)
{
    static const char *const NAMES[] = {"none", "opening", "waiting", "done", "failed"};
    return (unsigned)st < sizeof(NAMES) / sizeof(NAMES[0]) ? NAMES[st] : NAMES[0];
}

static void drop_url(void)
{
    free(s.url);
    s.url = NULL;
}

// Stores the account and its tokens, the tokens first: an account without
// them could only ask for a new sign-in. The session it had ends before
// that, or a renewal running now would put its own tokens over the new ones.
// When something can't be stored, a new account leaves nothing behind, and
// one that was there goes on.
static esp_err_t keep(const kb_integration_t *in, cJSON *doc)
{
    cJSON *before = kb_core_account_doc(in->id);
    if (before && in->account_stop) {
        in->account_stop();
    }
    cJSON *tokens = cJSON_DetachItemFromObjectCaseSensitive(doc, "tokens");
    esp_err_t err = tokens ? kb_core_account_tokens_save(in->id, tokens) : ESP_OK;
    cJSON_Delete(tokens);
    if (err == ESP_OK) {
        err = core_account_keep(in, doc);
    }
    if (err != ESP_OK && !before) {
        kb_core_account_tokens_save(in->id, NULL);
    } else if (err != ESP_OK && in->account_start) {
        in->account_start(before);
    }
    cJSON_Delete(before);
    return err;
}

static void link_task(void *arg)
{
    const kb_integration_t *in = arg;
    char why[64];
    cJSON *doc;
    esp_err_t err;
    bool stopped, again;
    do {
        why[0] = '\0';
        doc = cJSON_CreateObject();
        err = doc ? in->account_link(doc, why, sizeof(why)) : ESP_ERR_NO_MEM;
        core_lock();
        stopped = s.stop;
        // Left and opened again before the integration was back: once more.
        again = err == ESP_ERR_INVALID_STATE && !stopped;
        if (again) {
            drop_url();
            s.state = KB_LINK_OPENING;
        } else if (stopped || err != ESP_OK) {
            // Left, maybe at the last moment, or failed. From here on a new
            // one may start.
            drop_url();
            s.err = err;
            s.state = stopped ? KB_LINK_NONE : KB_LINK_FAILED;
            s.running = false;
        } else if (s.region[0]) {
            kb_json_set_str(doc, "region", s.region);
        }
        core_unlock();
        if (again) {
            cJSON_Delete(doc);
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    } while (again);
    if (stopped) {
        ESP_LOGI(TAG, "%s account: sign-in left", in->brand);
    } else {
        if (err == ESP_OK) {
            // Older versions read "pass"; this account never has one.
            kb_json_set_str(doc, "pass", "");
            err = keep(in, doc);
            core_lock();
            drop_url();
            s.err = err;
            s.state = err == ESP_OK ? KB_LINK_DONE : KB_LINK_FAILED;
            s.running = false;
            core_unlock();
        }
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "%s account: signed in", in->brand);
            kb_core_discover_integration(in->id);
        } else {
            ESP_LOGW(TAG, "%s account: sign-in failed: %s", in->brand, why[0] ? why : esp_err_to_name(err));
        }
    }
    cJSON_Delete(doc);
    core_emit(KB_EV_ACCOUNT, NULL);
    vTaskDelete(NULL);
}

esp_err_t kb_core_account_link_start(const char *integration, const char *region)
{
    const kb_integration_t *in = kb_core_integration_find(integration);
    if (!in || !in->account || !in->account->link || !in->account_link) {
        return ESP_ERR_NOT_FOUND;
    }
    region = region ? region : "";
    if (!kb_core_account_region_ok(integration, region)) {
        return ESP_ERR_INVALID_ARG;
    }
    core_lock();
    if (s.running && s.integ != in) {
        core_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    bool done = s.integ == in && s.state == KB_LINK_DONE && !s.seen;
    if (s.running || done) {
        // Opened again, a second tab, or another region chosen meanwhile:
        // the same page goes on. One just signed in to isn't asked for again.
        s.stop = false;
        if (!done) {
            strlcpy(s.region, region, sizeof(s.region));
        }
        core_unlock();
        return ESP_OK;
    }
    drop_url();
    s.integ = in;
    s.state = KB_LINK_OPENING;
    s.err = ESP_OK;
    s.stop = s.seen = false;
    s.running = true;
    strlcpy(s.region, region, sizeof(s.region));
    core_unlock();
    ESP_LOGI(TAG, "%s account: signing in on the service's page", in->brand);
    uint32_t stack = in->account->sign_in_stack ? in->account->sign_in_stack : 10240;
    if (xTaskCreate(link_task, "kb_link", stack, (void *)in, 4, NULL) != pdPASS) {
        core_lock();
        s.running = false;
        s.state = KB_LINK_NONE;
        core_unlock();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void kb_core_account_link_info(const char *integration, kb_link_info_t *out)
{
    memset(out, 0, sizeof(*out));
    core_lock();
    if (s.integ && strcmp(s.integ->id, integration) == 0 && !s.stop) {
        out->state = s.state;
        out->err = s.err;
        s.seen = s.seen || s.state == KB_LINK_DONE;
        if (s.state == KB_LINK_WAITING && s.url) {
            int64_t left = (s.until_us - esp_timer_get_time()) / 1000000;
            out->url = strdup(s.url);
            out->left_s = left > 0 ? (int)left : 0;
        }
    }
    core_unlock();
}

void kb_core_account_link_stop(const char *integration)
{
    core_lock();
    if (s.integ && strcmp(s.integ->id, integration) == 0) {
        if (s.running) {
            s.stop = true;   // its task sees that within a few seconds
        } else {
            s.state = KB_LINK_NONE;
        }
    }
    core_unlock();
}

void kb_core_account_link_page(const char *integration, const char *url, int valid_s)
{
    char *copy = strdup(url);
    core_lock();
    if (s.running && strcmp(s.integ->id, integration) == 0 && copy) {
        drop_url();
        s.url = copy;
        copy = NULL;
        s.until_us = esp_timer_get_time() + valid_s * 1000000LL;
        s.state = KB_LINK_WAITING;
    }
    core_unlock();
    free(copy);
    core_emit(KB_EV_ACCOUNT, NULL);
}

bool kb_core_account_link_stopped(const char *integration)
{
    core_lock();
    bool stop = !s.running || strcmp(s.integ->id, integration) != 0 || s.stop;
    core_unlock();
    return stop;
}
