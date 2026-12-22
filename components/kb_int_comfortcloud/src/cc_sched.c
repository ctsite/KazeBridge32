// SPDX-License-Identifier: GPL-3.0-or-later

#include "cc_sched.h"

#include <string.h>

// ---- The account's budget ----------------------------------------------------------

#define PER_US ((double)CC_BUDGET_HOUR / (3600.0 * CC_US))

static double budget_at(const cc_budget_t *b, int64_t now)
{
    if (!b->at_us) {
        return CC_BUDGET_HOLD;
    }
    double v = b->left + (double)(now - b->at_us) * PER_US;
    return v > CC_BUDGET_HOLD ? CC_BUDGET_HOLD : v;
}

bool cc_budget_take(cc_budget_t *b, int64_t now, bool must)
{
    b->left = budget_at(b, now);
    b->at_us = now > 0 ? now : 1;
    if (b->left < 1 && !must) {
        return false;
    }
    b->left -= 1;
    if (b->left < -CC_BUDGET_HOLD) {
        b->left = -CC_BUDGET_HOLD;
    }
    return true;
}

uint32_t cc_budget_wait_ms(const cc_budget_t *b, int64_t now)
{
    double v = budget_at(b, now);
    return v >= 1 ? 0 : (uint32_t)((1 - v) / PER_US / 1000) + 1;
}

uint32_t cc_interval_s(int units, bool on)
{
    uint32_t base = units > 0 ? (uint32_t)units * 80 : 0;
    if (base < 300) {
        base = 300;
    }
    if (on) {
        return base;
    }
    uint32_t most = base > 1800 ? base : 1800;
    return 3 * base < most ? 3 * base : most;
}

uint32_t cc_pause_begin(cc_pause_t *p, int64_t now)
{
    // One that comes long after the last starts over.
    if (!p->last_us || now - p->last_us > 8 * 3600 * CC_US) {
        p->step = 0;
    } else if (p->step < 4) {
        p->step++;
    }
    uint32_t s = 900u << p->step;
    p->last_us = now;
    p->until_us = now + s * CC_US;
    return s;
}

bool cc_pause_on(const cc_pause_t *p, int64_t now)
{
    return now < p->until_us;
}

// ---- A unit's reads ------------------------------------------------------------------

void cc_sched_init(cc_sched_t *s)
{
    memset(s, 0, sizeof(*s));
    s->cached_left = CC_LIVE_EVERY - 1;
}

static uint32_t ms_until(int64_t at, int64_t now)
{
    return at > now ? (uint32_t)((at - now) / 1000) + 1 : 1;
}

cc_read_t cc_sched_plan(const cc_sched_t *s, int64_t now, bool known, uint32_t *wait_ms)
{
    *wait_ms = 0;
    if (!s->seen) {
        if (now < s->due_us) { // it failed before
            *wait_ms = ms_until(s->due_us, now);
            return CC_READ_WAIT;
        }
        return known ? CC_READ_LIST : CC_READ_CACHED;
    }
    if (s->command_us) {
        int64_t at = s->command_us + CC_AFTER_COMMAND_S * CC_US;
        if (now < at) {
            *wait_ms = ms_until(at, now);
            return CC_READ_WAIT;
        }
        return CC_READ_LIVE;
    }
    if (now + CC_US < s->due_us) {
        // Early: a person wants a look, or kb_core does after a failure.
        if (now < s->quiet_until_us || now - s->read_us < CC_ASKED_GAP_S * CC_US) {
            *wait_ms = ms_until(s->due_us, now);
            return CC_READ_WAIT;
        }
        return CC_READ_LIVE;
    }
    return s->cached_left <= 0 ? CC_READ_LIVE : CC_READ_CACHED;
}

uint32_t cc_sched_done(cc_sched_t *s, int64_t now, cc_read_t what, cc_got_t got, uint32_t interval_s,
                       int64_t *start_us)
{
    int64_t next = now + interval_s * CC_US;
    s->read_us = now;
    if (got == CC_GOT_TROUBLE) {
        // Twice as long after each, up to half an hour. A command that
        // wasn't read back is waited for no longer.
        s->command_us = 0;
        uint32_t most = interval_s > 1800 ? interval_s : 1800;
        uint32_t again = s->seen ? interval_s : 60;
        for (int i = 0; i < s->troubles && again < most; i++) {
            again *= 2;
        }
        s->troubles++;
        s->due_us = now + (again < most ? again : most) * CC_US;
        return ms_until(s->due_us, now);
    }
    s->troubles = 0;
    if (what == CC_READ_LIVE) {
        s->command_us = 0;
        if (got == CC_GOT_STATE) {
            s->answered_live = true;
            s->live_fails = 0;
            s->cached_left = CC_LIVE_EVERY - 1;
        } else {
            if (s->live_fails < CC_LIVE_FAILS) {
                s->live_fails++;
            }
            s->cached_left = s->answered_live ? 0 : CC_LIVE_AGAIN;
        }
    } else if (what == CC_READ_CACHED && s->cached_left > 0) {
        s->cached_left--;
    } else if (what == CC_READ_LIST) {
        // The list has no temperatures: the first status follows, one unit
        // after the other rather than all at once.
        int64_t turn = (*start_us > now ? *start_us : now) + CC_START_SPACING_S * CC_US;
        *start_us = turn;
        next = turn < next ? turn : next;
    }
    s->seen = true;
    s->due_us = next;
    return ms_until(next, now);
}

void cc_sched_command(cc_sched_t *s, int64_t now, bool taken)
{
    if (taken) {
        s->command_us = now > 0 ? now : 1;
    } else {
        s->quiet_until_us = now + 5 * CC_US;
    }
}

void cc_sched_again(cc_sched_t *s, int64_t now)
{
    s->due_us = now;
    s->command_us = 0;
    s->troubles = 0;
    if (s->cached_left <= 0) {
        s->cached_left = 1;
    }
}

bool cc_sched_gone(const cc_sched_t *s)
{
    return s->answered_live && s->live_fails >= CC_LIVE_FAILS;
}
