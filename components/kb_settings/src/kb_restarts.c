// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_restarts.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

const char *kb_restart_cause_name(kb_restart_cause_t cause)
{
    static const char *const names[KB_RESTART_CAUSES] = {
        [KB_RESTART_POWER] = "power",
        [KB_RESTART_PLANNED] = "planned",
        [KB_RESTART_ROLLBACK] = "rollback",
        [KB_RESTART_LOW_VOLTAGE] = "low_voltage",
        [KB_RESTART_CRASH] = "crash",
        [KB_RESTART_WATCHDOG] = "watchdog",
        [KB_RESTART_OTHER] = "other",
    };
    return names[cause];
}

static kb_restart_cause_t cause_of(const char *reason)
{
    static const struct {
        const char *reason;
        kb_restart_cause_t cause;
    } known[] = {
        {"power_on", KB_RESTART_POWER},       {"reset_button", KB_RESTART_POWER},
        {"restart", KB_RESTART_PLANNED},      {"update", KB_RESTART_PLANNED},
        {"platform_switch", KB_RESTART_PLANNED}, {"restore", KB_RESTART_PLANNED},
        {"rollback", KB_RESTART_ROLLBACK},    {"brownout", KB_RESTART_LOW_VOLTAGE},
        {"crash", KB_RESTART_CRASH},          {"watchdog", KB_RESTART_WATCHDOG},
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (strcmp(known[i].reason, reason) == 0) {
            return known[i].cause;
        }
    }
    return KB_RESTART_OTHER;
}

void kb_restarts_clear(kb_restarts_t *r)
{
    memset(r->n, 0, sizeof(r->n));
    r->crash_after_h = KB_CRASH_AFTER_UNKNOWN;
    memset(r->crash_at, 0, sizeof(r->crash_at));
}

void kb_restarts_count(kb_restarts_t *r, uint32_t image, const char *reason, int64_t ran_s, const uint32_t *at)
{
    kb_restart_cause_t cause = cause_of(reason);
    const uint32_t before = r->image;
    if (before != image) {
        kb_restarts_clear(r);
        r->image = image;
        // An update that crashed during its self-test: the bootloader went
        // back to this image, and only the reason of the crash is left.
        if (before && (cause == KB_RESTART_CRASH || cause == KB_RESTART_WATCHDOG)) {
            cause = KB_RESTART_ROLLBACK;
        }
    }
    if (r->n[cause] < UINT16_MAX) {
        r->n[cause]++;
    }
    if (cause == KB_RESTART_CRASH || cause == KB_RESTART_WATCHDOG) {
        const int64_t h = ran_s / 3600;
        r->crash_after_h = ran_s < 0 ? KB_CRASH_AFTER_UNKNOWN : h < KB_CRASH_AFTER_UNKNOWN ? (uint16_t)h : KB_CRASH_AFTER_UNKNOWN - 1;
        if (at) {
            memcpy(r->crash_at, at, sizeof(r->crash_at));
        } else {
            memset(r->crash_at, 0, sizeof(r->crash_at));
        }
    }
}

void kb_crash_where(uint32_t at[KB_CRASH_AT], const uint32_t *trace, int n, uint32_t pc, const char *why,
                    bool (*in_code)(uint32_t))
{
    memset(at, 0, KB_CRASH_AT * sizeof(at[0]));
    uint32_t few[2];
    if (n < 1 || !trace[0]) {
        static const char ABORT[] = "abort() was called at PC 0x";
        const char *caller = strstr(why, ABORT);
        few[0] = caller ? (uint32_t)strtoul(caller + sizeof(ABORT) - 1, NULL, 16) : 0;
        few[1] = pc;
        trace = few;
        n = 2;
    }
    int k = 0;
    for (int i = 0; i < n && k < KB_CRASH_AT; i++) {
        if (in_code(trace[i])) {
            at[k++] = trace[i];
        } else if (i > 0) { // the first: a jump to nowhere, whose callers are good
            break;
        }
    }
}
