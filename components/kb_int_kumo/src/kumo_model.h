// SPDX-License-Identifier: GPL-3.0-or-later
//
// What the bridge knows about one unit and the rules that decide what is
// sent to it, the same on all three paths; and the timers and limits of the
// paths and the sign-ins. Time comes in as an argument, and there are no
// ESP-IDF headers: the host tests run all of it.
//
// The rule that matters most: a unit that is off gets nothing without a
// mode. On the local interface any other value switches it on. What is
// asked for meanwhile is kept, shown, and sent with the next power-on.

#pragma once

#include "kumo_proto.h"

typedef enum { KM_VIA_LOCAL = 0, KM_VIA_US, KM_VIA_CA } km_via_t;

typedef struct {
    bool have;
    km_state_t st;               // the last reading, gaps filled from the one before
    int64_t read_ms;
    km_caps_t caps;
    bool caps_local;             // from the adapter, which knows more than the cloud
    int8_t mode_on;              // the mode to switch it on in, -1 not known
    uint8_t vane_fixed;          // the position to go back to when the swing stops
    km_want_t kept;              // asked for while off
    km_want_t sent;              // sent, and not seen in a reading yet
    int64_t sent_ms;
    km_via_t sent_via;
    // The cloud hears of a local command minutes later.
    km_want_t local;
    int64_t local_ms;
    int64_t local_s;             // Unix time, 0 when the clock wasn't set
    // Whether a unit in the cloud is really there.
    uint8_t stand_ins;           // placeholder records in a row
    km_want_t watch;             // sent through the cloud, and not confirmed
    int64_t watch_ms;
    uint8_t lost;                // commands in a row that never showed
    bool dead;
    km_state_t dead_st;          // the reading it was given up on
} km_model_t;

void km_model_init(km_model_t *m, const km_caps_t *caps, int8_t mode_on);

typedef enum {
    KM_TAKEN = 0,
    KM_TAKE_SKIP,                // not a reading of the unit as it is now: keep the last one
    KM_TAKE_GONE,                // the unit isn't there; why says so
} km_take_t;
// A reading. now_s is Unix time, 0 when the clock isn't set.
km_take_t km_model_take(km_model_t *m, const km_state_t *r, km_via_t via, int64_t now_ms, int64_t now_s, char *why,
                        size_t why_len);

// Take capabilities; true when they changed. The cloud's never replace the
// adapter's own.
bool km_model_caps(km_model_t *m, const km_caps_t *caps, bool local);

// The state to show: the last reading, under what was sent and not seen
// yet, under what is kept for a unit that is off.
void km_model_shown(const km_model_t *m, km_state_t *out);

// A change without a power switch rests on whether the unit is on. When
// the last reading is no longer fresh, read first.
#define KM_FRESH_MS 10000
bool km_model_unsure(const km_model_t *m, const kb_change_t *chg, int64_t now_ms);

typedef enum {
    KM_PLAN_SEND = 0,            // *out holds the command
    KM_PLAN_KEPT,                // the unit is off: kept for later, nothing to send
    KM_PLAN_REFUSED,             // nothing in it that this unit has
} km_plan_t;
km_plan_t km_model_plan(km_model_t *m, const kb_change_t *chg, km_want_t *out);
// The command went out and was accepted.
void km_model_sent(km_model_t *m, const km_want_t *w, km_via_t via, int64_t now_ms, int64_t now_s);
// The cloud refused values because the unit is off: keep them instead.
void km_model_is_off(km_model_t *m, const km_want_t *w);
// Something sent hasn't shown in a reading yet.
bool km_model_waiting(const km_model_t *m, int64_t now_ms);

// ---- Which way to a unit ---------------------------------------------------------------------

typedef struct {
    uint8_t fails;               // local polls in a row that failed
    uint8_t refused;             // of those, refused in a row
    bool stale;                  // the adapter no longer takes the pair
    int64_t retry_ms;            // with the cloud serving: when to try the network again
    int64_t rest_ms;             // short of memory: leave it alone until then
} km_path_t;

#define KM_LOCAL_FAILS 3
#define KM_REFUSALS 5
#define KM_LOCAL_RETRY_MS (5 * 60 * 1000)
#define KM_STALE_RETRY_MS (30 * 60 * 1000)
#define KM_REST_MS (5 * 60 * 1000)

// Whether to ask the adapter now, for a unit that has an address and a pair.
bool km_path_local(const km_path_t *p, int64_t now_ms, bool cloud);
void km_path_result(km_path_t *p, km_local_t r, int64_t now_ms);

// ---- Refused sign-ins --------------------------------------------------------------------------

// The service answers a sign-in that comes too fast as a wrong password, so
// a stored password that was refused is tried again, ever more seldom:
// after 30 minutes, 2 hours, 6 hours, then once a day. Kept over a restart.
typedef struct {
    int32_t count;               // refusals in a row
    int64_t next_s;              // Unix time of the next try, 0 when the clock wasn't set
} km_ladder_t;

int32_t km_ladder_step(int32_t count);
void km_ladder_refused(km_ladder_t *l, int64_t now_s);
// Seconds until the next try, 0 for now. since_s: how long ago, by the
// bridge's own running time, the refusal or the last start was. Without a
// clock the whole step is waited out from there.
int64_t km_ladder_wait(const km_ladder_t *l, int64_t now_s, int64_t since_s);

// A person's own tries: after two refusals within 15 minutes the bridge
// asks no more until 15 minutes have passed.
#define KM_TRY_WINDOW_MS (15 * 60 * 1000)
typedef struct {
    int n;
    int64_t last_ms;
} km_tries_t;
bool km_tries_locked(const km_tries_t *t, int64_t now_ms);
void km_tries_refused(km_tries_t *t, int64_t now_ms);

// ---- The request budget --------------------------------------------------------------------------

// The service allows 50 requests a minute, perhaps shared with the phone.
// The bridge makes 30 at most, however many units there are; reads stop
// earlier, so a command always has room.
#define KM_BUDGET 30
#define KM_BUDGET_READS 25
#define KM_BUDGET_MS 60000
typedef struct {
    int64_t at[KM_BUDGET];       // when the last requests went out, a ring
    int next, n;
    int64_t reads_ms;            // no reads before this
    int64_t all_ms;              // nothing before this
} km_budget_t;

// Milliseconds to wait before the next request, 0 for none.
int64_t km_budget_wait(const km_budget_t *b, int64_t now_ms, bool command);
void km_budget_spent(km_budget_t *b, int64_t now_ms);
// What a reply says about the limit; -1 for a header that wasn't there.
void km_budget_reply(km_budget_t *b, int http, int remaining, int64_t reset, int64_t retry_after, int64_t now_ms,
                     int64_t now_s);
