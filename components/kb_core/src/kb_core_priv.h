// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_core internals shared by its source files.

#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"

#define KB_MAX_INTEGRATIONS 24 // one bit each in kb_discovery.c's uint32_t; tools/kb_config.py selftest counts them
#define KB_MAX_WAITERS 6
#define KB_MAX_SUBSCRIBERS 10

struct kb_unit {
    char key[4];                  // settings document key, "u00"
    cJSON *doc;                   // the unit document; protected by the core lock
    cJSON *cfg;                   // the integration's working copy of doc.cfg, its own task's only
    const kb_integration_t *integ; // NULL: not supported by this firmware
    void *drv;
    kb_unit_info_t info;          // protected by the core lock
    TaskHandle_t task;            // its own task on a full bridge; NULL on a reduced one
    bool running;                 // a task runs it, its own or the shared ones
    bool opened;                  // integ->open succeeded; the running task's only
    bool busy;                    // a shared task is talking to it (core lock)
    int64_t open_at;              // next open attempt after a failure

    kb_change_t pending;
    bool has_pending;
    int64_t pending_since_ms;     // when the pending change began to wait
    int64_t send_at_ms;           // when it goes out (kb_change_due)
    struct {
        kb_done_cb cb;
        void *ctx;
    } waiters[KB_MAX_WAITERS];
    int n_waiters;

    bool poll_now;
    bool removing;
    uint32_t gap_ms;
    uint32_t poll_ms;
    int64_t last_req_end_ms;
    int64_t next_poll_ms;
    int failures;
    int day_key;
    bool logged_offline;
    char error[KB_ERR_LEN];       // why the request running now failed, from the driver; "" = none given (core lock)
    uint32_t left_out;            // KB_CHG_* the driver didn't send of the change it applies (its task only)
    bool info_changed;            // connection or device details changed since the last good poll (core lock)
    kb_meter_t meter;             // the energy meter's total (kb_unit_set_energy); the unit's task
    double meter_reading;         // set by the poll running now, NAN when none
    int meter_saved_day;          // day_key when the unit document last took the meter
};

typedef struct {
    kb_account_state_t state;
    char error[64];
} kb_account_rt_t;

typedef struct {
    SemaphoreHandle_t lock; // recursive
    const kb_integration_t *integ[KB_MAX_INTEGRATIONS];
    kb_account_rt_t acct[KB_MAX_INTEGRATIONS];
    int n_integ;
    kb_unit_t *units[CONFIG_KB_MAX_UNITS];
    int n_units;
    struct {
        kb_event_cb cb;
        void *ctx;
    } subs[KB_MAX_SUBSCRIBERS];
    int n_subs;
    SemaphoreHandle_t tls;
    int tls_slots;
    char tls_keepers[2][12]; // services that keep a TLS connection (kb_core_tls_keeper)
    SemaphoreHandle_t poll_slots;
    char mac_hex[13];
    kb_edition_t edition;
    bool shared;                  // a reduced bridge: two shared tasks run every unit
    TaskHandle_t poll_task;       // shared: opens and polls units in turn
    TaskHandle_t cmd_task;        // shared: runs commands
    uint32_t shared_stack;
    int cmd_next;                 // shared: where the command task looks first
    const char *edition_reason;
    bool psram;
    int max_units;
    const char *skipped[KB_MAX_INTEGRATIONS]; // integrations the edition doesn't run
    int n_skipped;
    bool started;
    bool online;            // the network has been up since the start
    int64_t first_poll_ms;  // the earliest first poll of the next unit to open
} kb_core_t;

extern kb_core_t g_core;

static inline void core_lock(void)
{
    xSemaphoreTakeRecursive(g_core.lock, portMAX_DELAY);
}

static inline void core_unlock(void)
{
    xSemaphoreGiveRecursive(g_core.lock);
}

int64_t core_now_ms(void);
void core_emit(kb_event_t ev, const char *unit_id);
void core_unit_brand(kb_unit_t *u); // brand and maker from its integration
int core_integ_index(const char *id);
kb_unit_t *core_find_unit(const char *id); // with the lock held
esp_err_t core_start_unit(kb_unit_t *u);
// Take back the unit registered last, which has no task. With the lock held.
void core_unit_undo_add(kb_unit_t *u);
// Whether internal RAM has room for one more unit of this integration,
// next to what the network, the web UI and the platform keep.
bool core_unit_fits(const kb_integration_t *in, const cJSON *cfg, int units_after);
kb_unit_t *core_unit_from_doc(const char *key, cJSON *doc);
bool core_unit_exists(const char *id);

// Run `fn(arg)` in a temporary task with a large stack and wait for it.
// Run fn(arg) in a task of its own, waiting at most timeout_ms. When the
// wait ends first, *abandoned is set: the worker then owns arg and hands
// it to drop() when it ends, which must free it (and wipe any secret in
// it). The result alone doesn't tell: fn may answer ESP_ERR_TIMEOUT itself.
esp_err_t core_run_in_worker(esp_err_t (*fn)(void *arg), void (*drop)(void *arg), void *arg, uint32_t stack,
                             uint32_t timeout_ms, bool *abandoned);

// Stores the document of an account just signed in and starts its session.
esp_err_t core_account_keep(const kb_integration_t *in, cJSON *doc);

void core_discovery_init(void);
// Drops what discovery found for an integration (its account signed out).
void core_discovery_forget(const char *integration);
