// SPDX-License-Identifier: GPL-3.0-or-later
//
// How often the bridge restarted, and why. Counted at every start and kept
// in the system records; usage statistics report the counts and clear them
// (docs/usage-statistics.md). No ESP-IDF headers here, so test/host/ covers
// it.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KB_RESTART_POWER = 0,   // the power connected again, or the reset button
    KB_RESTART_PLANNED,     // asked for: from the page, for an update
    KB_RESTART_ROLLBACK,    // an update went back to this version
    KB_RESTART_LOW_VOLTAGE,
    KB_RESTART_CRASH,
    KB_RESTART_WATCHDOG,    // something hung
    KB_RESTART_OTHER,
    KB_RESTART_CAUSES
} kb_restart_cause_t;

#define KB_CRASH_AFTER_UNKNOWN UINT16_MAX
#define KB_CRASH_AT 8 // as text they still fit one value of the statistics

// Stored as it is. An image with another layout is another image, and
// starts to count from zero anyway.
typedef struct {
    uint32_t image; // whose restarts these are, 0 before the first
    uint16_t n[KB_RESTART_CAUSES];
    uint16_t crash_after_h; // hours it had run at the last crash or hang
    // Where in this image that was, then the callers, up to a 0. Nothing
    // but addresses of its code.
    uint32_t crash_at[KB_CRASH_AT];
} kb_restarts_t;

// "power", "planned", "rollback", "low_voltage", "crash", "watchdog", "other".
const char *kb_restart_cause_name(kb_restart_cause_t cause);

// Counts one start. image tells this firmware from any other: a crash says
// something about the image that crashed, so another one starts at zero.
// reason is what kb_sys_restart_reason() gives; ran_s how long the bridge
// had run when it crashed, below 0 when that isn't known; at where, or NULL.
void kb_restarts_count(kb_restarts_t *r, uint32_t image, const char *reason, int64_t ran_s, const uint32_t *at);

// Where a crash happened, from what the panic handler left: its trace of n
// addresses, or without one (RISC-V) the caller that abort()'s text names
// and the pc. A damaged stack can hold anything, somebody's data included,
// so only what in_code() knows as code is taken, and nothing behind the
// first address that isn't.
void kb_crash_where(uint32_t at[KB_CRASH_AT], const uint32_t *trace, int n, uint32_t pc, const char *why,
                    bool (*in_code)(uint32_t));

// Zero again, for the same image.
void kb_restarts_clear(kb_restarts_t *r);

#ifdef __cplusplus
}
#endif
