// SPDX-License-Identifier: GPL-3.0-or-later
//
// When the bridge may ask Comfort Cloud, and for what. The service blocks
// accounts that ask too much, for up to a day and on the person's phone
// too, so every request comes out of one budget for the account, and each
// unit plans its reads here. Times are microseconds of one clock that only
// goes forward. No ESP-IDF headers, so the host tests build it.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CC_US 1000000LL

// ---- The account's budget ----------------------------------------------------------

#define CC_BUDGET_HOUR 60 // requests an hour
#define CC_BUDGET_HOLD 15 // the most saved up

typedef struct {
    double left;     // may go below 0: a person's commands are always sent
    int64_t at_us;   // 0 before the first use
} cc_budget_t;

// Take one request. `must` for a person's command or sign-in.
bool cc_budget_take(cc_budget_t *b, int64_t now_us, bool must);
// How long until the next one, 0 when there is one now.
uint32_t cc_budget_wait_ms(const cc_budget_t *b, int64_t now_us);

// Between two reads of a unit, with `units` of them in the account.
uint32_t cc_interval_s(int units, bool on);

// After HTTP 429: 15 minutes, then 30, 60, 120, 240 while they go on.
typedef struct {
    int step;
    int64_t until_us, last_us;
} cc_pause_t;

uint32_t cc_pause_begin(cc_pause_t *p, int64_t now_us); // seconds
bool cc_pause_on(const cc_pause_t *p, int64_t now_us);

// ---- A unit's reads ------------------------------------------------------------------

typedef enum {
    CC_READ_WAIT = 0, // nothing now; look again after *wait_ms
    CC_READ_LIST,     // its entry in the device list, one request for every unit
    CC_READ_CACHED,   // what the service last heard
    CC_READ_LIVE,     // ask the unit
} cc_read_t;

typedef enum {
    CC_GOT_STATE = 0,
    CC_GOT_NO_ANSWER, // a live read, but the service couldn't reach the unit
    CC_GOT_TROUBLE,   // the service answered nothing usable
} cc_got_t;

#define CC_LIVE_EVERY 6          // every sixth read is live
#define CC_LIVE_AGAIN 10         // cached reads after a live one failed, on a unit that never answered one
#define CC_LIVE_FAILS 3          // live reads in a row without an answer, before the unit counts as gone
#define CC_AFTER_COMMAND_S 8     // the read after a command
#define CC_START_SPACING_S 20    // between the units' first reads after a start
#define CC_ASKED_GAP_S 30        // between two reads a person asks for

typedef struct {
    bool seen;             // a state was read since the start
    int64_t due_us;        // the next planned read
    int64_t command_us;    // a command not read back yet, 0 for none
    int64_t read_us;       // the last read
    int64_t quiet_until_us; // kb_core looks at a unit soon after a failed command: not a reason to read
    int cached_left;       // cached reads before the next live one
    int live_fails;
    bool answered_live;    // it answered a live read since the start
    int troubles;          // reads in a row that got nothing usable
} cc_sched_t;

void cc_sched_init(cc_sched_t *s);

// What to read when kb_core asks for the unit's state. `known`: its
// capabilities are known from before, so the device list is enough for
// the first state.
cc_read_t cc_sched_plan(const cc_sched_t *s, int64_t now_us, bool known, uint32_t *wait_ms);

// A read ended. `interval_s` is cc_interval_s's, *start_us the account's
// turn for first reads, which each unit moves on. Returns the milliseconds
// until the next read.
uint32_t cc_sched_done(cc_sched_t *s, int64_t now_us, cc_read_t what, cc_got_t got, uint32_t interval_s,
                       int64_t *start_us);

// A command was taken, or failed.
void cc_sched_command(cc_sched_t *s, int64_t now_us, bool taken);

// The account works again after polls failed without it: the unit is due
// now, for a cached read, since all of them come at once.
void cc_sched_again(cc_sched_t *s, int64_t now_us);

// The unit answered live reads before and no longer does.
bool cc_sched_gone(const cc_sched_t *s);

#ifdef __cplusplus
}
#endif
