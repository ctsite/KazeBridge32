// SPDX-License-Identifier: GPL-3.0-or-later
//
// See kumo_model.h.

#include "kumo_model.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define VALUES (KM_W_COOL | KM_W_HEAT | KM_W_FAN | KM_W_VANE | KM_W_MID)
#define SILENT_S 900              // the cloud hasn't heard the unit for this long: unreachable
#define STAND_INS 5
#define LOST_MS 60000             // a command not confirmed by then counts as lost
#define LOCAL_NEWS_MS (5 * 60 * 1000) // how long the cloud can lag behind a local command

// How long a unit may go on reporting its old values after a command.
static int64_t hold_ms(km_via_t via)
{
    return via == KM_VIA_LOCAL ? 15000 : via == KM_VIA_US ? 30000 : 20000;
}

void km_model_init(km_model_t *m, const km_caps_t *caps, int8_t mode_on)
{
    memset(m, 0, sizeof(*m));
    km_state_init(&m->st);
    m->caps = *caps;
    m->mode_on = mode_on;
    m->vane_fixed = KM_VANE_AUTO;
}

static bool offers(const km_caps_t *caps, int mode)
{
    return mode >= 0 && mode < KB_MODE_COUNT && (caps->modes & KB_MODE_BIT(mode));
}

static bool same(float a, float b)
{
    return fabsf(a - b) < 0.01f;
}

// Which parts of a command a reading shows.
static uint8_t shows(const km_state_t *st, const km_want_t *w)
{
    uint8_t s = 0;
    s |= !st->power ? KM_W_OFF : 0;
    s |= st->power && st->mode == (int8_t)w->mode ? KM_W_MODE : 0;
    s |= same(st->cool, w->cool) ? KM_W_COOL : 0;
    s |= same(st->heat, w->heat) ? KM_W_HEAT : 0;
    s |= st->fan == w->fan ? KM_W_FAN : 0;
    s |= st->vane == w->vane ? KM_W_VANE : 0;
    return s & w->mask;
}

// Lay `from` over `into`: a later command over an earlier one.
static void lay(km_want_t *into, const km_want_t *from)
{
    if (from->mask & KM_W_OFF) {
        into->mask &= (uint8_t)~KM_W_MODE;
    }
    if (from->mask & KM_W_MODE) {
        into->mask &= (uint8_t)~KM_W_OFF;
        into->mode = from->mode;
    }
    into->cool = from->mask & KM_W_COOL ? from->cool : into->cool;
    into->heat = from->mask & KM_W_HEAT ? from->heat : into->heat;
    into->mid = from->mask & KM_W_MID ? from->mid : into->mid;
    into->fan = from->mask & KM_W_FAN ? from->fan : into->fan;
    into->vane = from->mask & KM_W_VANE ? from->vane : into->vane;
    into->mask |= from->mask;
}

static void lay_state(km_state_t *st, const km_want_t *w)
{
    if (w->mask & KM_W_OFF) {
        st->power = false;
        st->mode = -1;
    } else if (w->mask & KM_W_MODE) {
        st->power = true;
        st->mode = (int8_t)w->mode;
    }
    st->cool = w->mask & KM_W_COOL ? w->cool : st->cool;
    st->heat = w->mask & KM_W_HEAT ? w->heat : st->heat;
    st->fan = w->mask & KM_W_FAN ? w->fan : st->fan;
    st->vane = w->mask & KM_W_VANE ? w->vane : st->vane;
}

// The mode a power-on without one uses.
static int8_t power_on_mode(const km_model_t *m)
{
    if (offers(&m->caps, m->mode_on)) {
        return m->mode_on;
    }
    if (offers(&m->caps, m->st.prev_mode)) {
        return m->st.prev_mode;
    }
    if (offers(&m->caps, KB_MODE_AUTO)) {
        return KB_MODE_AUTO;
    }
    for (int i = KB_MODE_COOL; i < KB_MODE_COUNT; i++) {
        if (offers(&m->caps, i)) {
            return (int8_t)i;
        }
    }
    return KB_MODE_COOL;
}

void km_model_shown(const km_model_t *m, km_state_t *out)
{
    *out = m->st;
    out->mid = NAN;
    lay_state(out, &m->sent);
    if (!out->power) {
        // Shown in the mode, and with the values, it will be switched on in.
        km_want_t k = m->kept;
        k.mask &= VALUES;
        lay_state(out, &k);
        out->mode = m->kept.mask & KM_W_MODE ? (int8_t)m->kept.mode : power_on_mode(m);
        out->mid = m->kept.mask & KM_W_MID ? m->kept.mid : NAN;
    }
}

// ---- Readings -------------------------------------------------------------------------

// A cloud record from before the last local command.
static bool older(const km_model_t *m, const km_state_t *r, int64_t now_ms, int64_t now_s)
{
    if (!m->local.mask || now_ms - m->local_ms >= LOCAL_NEWS_MS) {
        return false;
    }
    int64_t at = r->updated_s ? r->updated_s : r->silent_s >= 0 && now_s ? now_s - r->silent_s : 0;
    if (at && m->local_s) {
        return at < m->local_s;
    }
    // Without a clock the values tell.
    return shows(r, &m->local) != (m->local.mask & (uint8_t)~KM_W_MID);
}

static bool differs(const km_state_t *a, const km_state_t *b)
{
    const float fa[] = {a->cool, a->heat, a->room, a->humidity}, fb[] = {b->cool, b->heat, b->room, b->humidity};
    for (int i = 0; i < 4; i++) {
        if (isnan(fa[i]) != isnan(fb[i]) || (!isnan(fa[i]) && !same(fa[i], fb[i]))) {
            return true;
        }
    }
    return a->power != b->power || a->mode != b->mode || a->fan != b->fan || a->vane != b->vane ||
           a->pending_cool != b->pending_cool || a->pending_heat != b->pending_heat;
}

// Commands through the cloud are answered even when they reach nothing. Two
// in a row that never show in a reading: the unit isn't there, until
// something in its readings changes.
static void watch(km_model_t *m, int64_t now_ms)
{
    if (m->dead && differs(&m->st, &m->dead_st)) {
        m->dead = false;
        m->lost = 0;
    }
    if (!m->watch.mask) {
        return;
    }
    uint8_t left = m->watch.mask & (uint8_t)~shows(&m->st, &m->watch);
    left |= m->st.pending_cool ? m->watch.mask & KM_W_COOL : 0;
    left |= m->st.pending_heat ? m->watch.mask & KM_W_HEAT : 0;
    if (!left) {
        m->watch.mask = 0;
        m->lost = 0;
        m->dead = false;
    } else if (now_ms - m->watch_ms >= LOST_MS) {
        m->watch.mask = 0;
        if (++m->lost >= 2) {
            m->dead = true;
            m->dead_st = m->st;
        }
    }
}

km_take_t km_model_take(km_model_t *m, const km_state_t *r, km_via_t via, int64_t now_ms, int64_t now_s, char *why,
                        size_t why_len)
{
    why[0] = '\0';
    if (via != KM_VIA_LOCAL) {
        if (r->placeholder) {
            if (m->stand_ins < STAND_INS) {
                m->stand_ins++;
                return KM_TAKE_SKIP;
            }
            snprintf(why, why_len, "The cloud has no reading of the unit");
            return KM_TAKE_GONE;
        }
        m->stand_ins = 0;
        if (!r->connected || r->silent_s >= SILENT_S) {
            snprintf(why, why_len, "The unit is offline in the cloud");
            return KM_TAKE_GONE;
        }
        if (older(m, r, now_ms, now_s)) {
            return KM_TAKE_SKIP;
        }
    }
    km_state_t st = *r;
    if (st.power && st.mode < 0) {
        // On, in a mode this code has no word for: as it was.
        st.mode = m->st.power ? m->st.mode : m->mode_on;
    }
    st.cool = isnan(st.cool) ? m->st.cool : st.cool;
    st.heat = isnan(st.heat) ? m->st.heat : st.heat;
    st.fan = st.fan == KM_FAN_UNKNOWN ? m->st.fan : st.fan;
    st.vane = st.vane == KM_VANE_UNKNOWN ? m->st.vane : st.vane;
    st.prev_mode = st.prev_mode < 0 ? m->st.prev_mode : st.prev_mode;
    m->st = st;
    m->have = true;
    m->read_ms = now_ms;

    m->sent.mask &= (uint8_t)~shows(&st, &m->sent);
    if (now_ms - m->sent_ms >= hold_ms(m->sent_via)) {
        m->sent.mask = 0;
    }
    if (st.power && !(m->sent.mask & KM_W_OFF)) {
        // On, and not by a power-on of ours that would have carried what
        // was kept: switched on elsewhere, with its own values.
        m->kept.mask = 0;
        m->mode_on = st.mode >= 0 && !(m->sent.mask & KM_W_MODE) ? st.mode : m->mode_on;
    }
    if (st.vane >= KM_VANE_AUTO && st.vane < KM_VANE_SWING) {
        m->vane_fixed = st.vane;
    }
    if (st.humidity > 0) {
        m->caps.humidity = true;
    }
    if (via == KM_VIA_LOCAL) {
        m->watch.mask = 0;
        m->lost = 0;
        m->dead = false;
        return KM_TAKEN;
    }
    watch(m, now_ms);
    if (m->dead) {
        snprintf(why, why_len, "Commands no longer reach the unit");
        return KM_TAKE_GONE;
    }
    return KM_TAKEN;
}

bool km_model_caps(km_model_t *m, const km_caps_t *caps, bool local)
{
    if (m->caps_local && !local) {
        return false;
    }
    m->caps_local = local;
    km_caps_t c = *caps;
    c.humidity = m->caps.humidity || caps->humidity; // known once a number has been seen
    if (km_caps_same(&c, &m->caps)) {
        return false;
    }
    m->caps = c;
    return true;
}

// ---- Commands -------------------------------------------------------------------------

bool km_model_unsure(const km_model_t *m, const kb_change_t *chg, int64_t now_ms)
{
    return !m->have || (!(chg->mask & KB_CHG_POWER) && now_ms - m->read_ms > KM_FRESH_MS);
}

static float clamp(float t, km_range_t r)
{
    t = roundf(t * 2) / 2;
    return t < r.min ? r.min : t > r.max ? r.max : t;
}

// What the change asks for besides power and mode, in the unit's terms.
// `mode` is the one the unit is in, or will be switched on in, afterwards.
static void values_of(const km_model_t *m, const kb_change_t *chg, int mode, km_want_t *v)
{
    const km_caps_t *caps = &m->caps;
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        int sm = chg->setpoint_mode >= 0 && chg->setpoint_mode < KB_MODE_COUNT ? chg->setpoint_mode : mode;
        if (sm == KB_MODE_COOL || (sm == KB_MODE_DRY && caps->dry_target)) {
            v->cool = clamp(chg->setpoint, caps->cool);
            v->mask |= KM_W_COOL;
        } else if (sm == KB_MODE_HEAT && offers(caps, KB_MODE_HEAT)) {
            v->heat = clamp(chg->setpoint, caps->heat);
            v->mask |= KM_W_HEAT;
        } else if (sm == KB_MODE_AUTO && offers(caps, KB_MODE_AUTO)) {
            v->mid = clamp(chg->setpoint, caps->autom);
            v->mask |= KM_W_MID;
        }
    }
    if ((chg->mask & KB_CHG_FAN) && caps->fans && (chg->fan != KB_FAN_AUTO || caps->fan_auto)) {
        v->fan = km_fan_from_kb(chg->fan, caps->fans);
        v->mask |= KM_W_FAN;
    }
    if ((chg->mask & KB_CHG_SWING_V) && caps->swing) {
        v->vane = chg->swing_v ? KM_VANE_SWING : m->vane_fixed;
        v->mask |= KM_W_VANE;
    }
}

km_plan_t km_model_plan(km_model_t *m, const kb_change_t *chg, km_want_t *out)
{
    memset(out, 0, sizeof(*out));
    km_state_t cur, bare = m->st;
    km_model_shown(m, &cur);
    lay_state(&bare, &m->sent); // without what is kept

    bool to_off = (chg->mask & KB_CHG_POWER) && !chg->power;
    bool to_on = (chg->mask & KB_CHG_POWER) && chg->power;
    bool to_mode = (chg->mask & KB_CHG_MODE) && offers(&m->caps, chg->mode);
    if ((chg->mask & KB_CHG_MODE) && !to_mode && !to_off) {
        return KM_PLAN_REFUSED; // not switched on in another mode instead
    }
    int mode = to_mode ? chg->mode : cur.mode;
    if (mode < 0) {
        mode = power_on_mode(m);
    }
    km_want_t v = {0};
    values_of(m, chg, mode, &v);

    if (to_off || (!to_on && !cur.power)) {
        // Off, or about to be: nothing but the "off" itself goes out.
        if (to_mode) {
            v.mask |= KM_W_MODE;
            v.mode = chg->mode;
        }
        if (!to_off && !v.mask) {
            return KM_PLAN_REFUSED;
        }
        lay(&m->kept, &v);
        out->mask = to_off ? KM_W_OFF : 0;
        return to_off ? KM_PLAN_SEND : KM_PLAN_KEPT;
    }

    // What was kept while it was off, then what is asked for now.
    km_want_t w = {0};
    if (!cur.power) {
        w = m->kept;
        w.mask &= VALUES;
    }
    lay(&w, &v);
    if (mode == KB_MODE_AUTO) {
        if (w.mask & KM_W_MID) {
            // A band already in use keeps its width. Otherwise the two
            // setpoints come from two modes, and their distance means nothing.
            bool was_auto = cur.power ? cur.mode == KB_MODE_AUTO
                                      : m->mode_on == KB_MODE_AUTO && !(m->kept.mask & KM_W_MODE);
            float width = bare.cool - bare.heat;
            km_band(w.mid, was_auto && width >= KM_BAND_MIN ? width : KM_BAND_NEW, m->caps.autom, &w.heat, &w.cool);
            w.mask |= KM_W_COOL | KM_W_HEAT;
        } else {
            // One edge alone would only push the other one away.
            w.mask &= (uint8_t)~(KM_W_COOL | KM_W_HEAT);
        }
    }
    w.mask &= (uint8_t)~KM_W_MID;
    if (to_mode || to_on || !m->st.power || !cur.power) {
        w.mask |= KM_W_MODE;
        w.mode = (uint8_t)mode;
    }
    if (!w.mask) {
        return KM_PLAN_REFUSED;
    }
    w.unit_on = m->st.power && cur.power;
    *out = w;
    return KM_PLAN_SEND;
}

void km_model_sent(km_model_t *m, const km_want_t *w, km_via_t via, int64_t now_ms, int64_t now_s)
{
    lay(&m->sent, w);
    m->sent_ms = now_ms;
    m->sent_via = via;
    if (w->mask & KM_W_MODE) {
        m->kept.mask = 0;
        m->mode_on = (int8_t)w->mode;
    }
    if (via == KM_VIA_LOCAL) {
        lay(&m->local, w);
        m->local_ms = now_ms;
        m->local_s = now_s;
        m->watch.mask = 0;
        return;
    }
    m->local.mask = 0;
    // A value the cloud shows already brings no news to wait for.
    km_want_t news = *w;
    news.mask &= (uint8_t)~shows(&m->st, w);
    if (news.mask) {
        lay(&m->watch, &news);
        m->watch_ms = now_ms;
    }
}

void km_model_is_off(km_model_t *m, const km_want_t *w)
{
    m->st.power = false;
    m->st.mode = -1;
    m->sent.mask &= (uint8_t)~(KM_W_OFF | KM_W_MODE);
    km_want_t v = *w;
    v.mask &= VALUES;
    if ((v.mask & KM_W_COOL) && (v.mask & KM_W_HEAT)) {
        v.mask = (uint8_t)((v.mask & ~(KM_W_COOL | KM_W_HEAT)) | KM_W_MID);
        v.mid = km_band_middle(v.heat, v.cool);
    }
    lay(&m->kept, &v);
}

bool km_model_waiting(const km_model_t *m, int64_t now_ms)
{
    return m->sent.mask && now_ms - m->sent_ms < hold_ms(m->sent_via);
}

// ---- Which way to a unit ---------------------------------------------------------------------

bool km_path_local(const km_path_t *p, int64_t now_ms, bool cloud)
{
    if (now_ms < p->rest_ms) {
        return false;
    }
    if (p->stale) {
        return now_ms >= p->retry_ms;
    }
    return p->fails < KM_LOCAL_FAILS || !cloud || now_ms >= p->retry_ms;
}

void km_path_result(km_path_t *p, km_local_t r, int64_t now_ms)
{
    if (r == KM_LOCAL_OK || r == KM_LOCAL_VALUE) {
        memset(p, 0, sizeof(*p)); // it answers, and to this pair
        return;
    }
    p->fails += p->fails < 250;
    p->refused = r == KM_LOCAL_REFUSED ? (uint8_t)(p->refused + (p->refused < 250)) : 0;
    p->stale = p->stale || p->refused >= KM_REFUSALS;
    p->retry_ms = now_ms + (p->stale ? KM_STALE_RETRY_MS : KM_LOCAL_RETRY_MS);
    if (r == KM_LOCAL_MEMORY) {
        p->rest_ms = now_ms + KM_REST_MS;
    }
}

// ---- Refused sign-ins --------------------------------------------------------------------------

int32_t km_ladder_step(int32_t count)
{
    static const int32_t STEP[] = {0, 30 * 60, 2 * 3600, 6 * 3600, 24 * 3600};
    return STEP[count < 0 ? 0 : count > 4 ? 4 : count];
}

void km_ladder_refused(km_ladder_t *l, int64_t now_s)
{
    l->count += l->count < 1000;
    l->next_s = now_s ? now_s + km_ladder_step(l->count) : 0;
}

int64_t km_ladder_wait(const km_ladder_t *l, int64_t now_s, int64_t since_s)
{
    int64_t step = km_ladder_step(l->count);
    int64_t left = l->next_s && now_s ? l->next_s - now_s : step - since_s;
    return left < 0 ? 0 : left > step ? step : left;
}

bool km_tries_locked(const km_tries_t *t, int64_t now_ms)
{
    return t->n >= 2 && now_ms - t->last_ms < KM_TRY_WINDOW_MS;
}

void km_tries_refused(km_tries_t *t, int64_t now_ms)
{
    t->n = t->n && now_ms - t->last_ms < KM_TRY_WINDOW_MS ? t->n + 1 : 1;
    t->last_ms = now_ms;
}

// ---- The request budget --------------------------------------------------------------------------

int64_t km_budget_wait(const km_budget_t *b, int64_t now_ms, bool command)
{
    int64_t until = b->all_ms;
    if (!command && b->reads_ms > until) {
        until = b->reads_ms;
    }
    int most = command ? KM_BUDGET : KM_BUDGET_READS;
    if (b->n >= most) {
        // Room again when the request `most` back is a minute old.
        int64_t at = b->at[(b->next - most + 2 * KM_BUDGET) % KM_BUDGET] + KM_BUDGET_MS;
        until = at > until ? at : until;
    }
    return until > now_ms ? until - now_ms : 0;
}

void km_budget_spent(km_budget_t *b, int64_t now_ms)
{
    b->at[b->next] = now_ms;
    b->next = (b->next + 1) % KM_BUDGET;
    b->n += b->n < KM_BUDGET;
}

void km_budget_reply(km_budget_t *b, int http, int remaining, int64_t reset, int64_t retry_after, int64_t now_ms,
                     int64_t now_s)
{
    if (http == 429) {
        int64_t wait = retry_after < 60 ? 60 : retry_after > 3600 ? 3600 : retry_after;
        b->all_ms = now_ms + wait * 1000;
        return;
    }
    if (remaining >= 0 && remaining < 10) {
        // Seconds to go, or the Unix time of the reset: which one isn't known.
        int64_t wait = reset > 1000000000 ? (now_s ? reset - now_s : 60) : reset;
        wait = wait < 1 || wait > 60 ? 60 : wait;
        b->reads_ms = now_ms + wait * 1000;
    }
}
