// SPDX-License-Identifier: GPL-3.0-or-later
//
// dsiot (adapter firmware 2.8 and later): request bodies, reading the
// reply tree by resource (fr) and property path (pn), and building writes.
// Plain C, host-tested.
//
// Replies look like {"responses":[{"fr":"/dsiot/edge/adr_0100.dgc_status",
// "pc":{"pn":"dgc_status","pch":[{"pn":"e_1002","pch":[{"pn":"e_3001",
// "pch":[{"pn":"p_01","pv":"0200","md":{...}}]}]}]},"rsc":2000}]}.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "daikin_json.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DSIOT_PATH "/dsiot/multireq"
#define DSIOT_FR_ADP_I "/dsiot/edge.adp_i"
#define DSIOT_FR_ADP_D "/dsiot/edge.adp_d"
#define DSIOT_FR_DEV_I "/dsiot/edge.dev_i"
#define DSIOT_FR_INDOOR "/dsiot/edge/adr_0100.dgc_status"
#define DSIOT_FR_OUTDOOR "/dsiot/edge/adr_0200.dgc_status"
#define DSIOT_FR_WEEK "/dsiot/edge/adr_0100.i_power.week_power"
#define DSIOT_FR_YEAR "/dsiot/edge/adr_0100.i_power.year_power"

// Request bodies. Status polls ask for values only (filter=pv); the
// metadata (md: accepted modes, setpoint ranges, swing support, power
// step) comes with the unfiltered resource, read once per resource.
extern const char DSIOT_REQ_PROBE[];   // adp_i
extern const char DSIOT_REQ_IDENT[];   // adp_i, adp_d (probe by address)
extern const char DSIOT_REQ_INFO[];    // adp_i, adp_d, dev_i
extern const char DSIOT_REQ_STATUS[];  // indoor and outdoor status, values only
extern const char DSIOT_REQ_MD_INDOOR[];
extern const char DSIOT_REQ_MD_OUTDOOR[];
extern const char DSIOT_REQ_HISTORY[]; // energy per day and per month, values only

// The properties this integration reads or writes.
typedef enum {
    DP_POWER = 0,     // indoor e_A002/p_01: "01" on
    DP_OPERATE,       // indoor e_3003/p_2D: "00" power on, "01" power off, "02" setting (write only)
    DP_MODE,          // indoor e_3001/p_01
    DP_SP_COOL,       // e_3001/p_02
    DP_SP_HEAT,       // e_3001/p_03
    DP_SP_AUTO,       // e_3001/p_1D
    DP_COOL_X1,       // e_3001/p_0B, sent with the cooling setpoint
    DP_COOL_X2,       // e_3001/p_0C, sent with the cooling setpoint
    DP_FAN_COOL,      // e_3001/p_09
    DP_FAN_HEAT,      // e_3001/p_0A
    DP_FAN_AUTO,      // e_3001/p_26
    DP_FAN_DRY,       // e_3001/p_27
    DP_FAN_FAN,       // e_3001/p_28
    DP_SWV_COOL,      // e_3001/p_05 vertical swing, cooling
    DP_SWH_COOL,      // e_3001/p_06 horizontal
    DP_SWV_HEAT,      // p_07
    DP_SWH_HEAT,      // p_08
    DP_SWV_AUTO,      // p_20
    DP_SWH_AUTO,      // p_21
    DP_SWV_DRY,       // p_22
    DP_SWH_DRY,       // p_23
    DP_SWV_FAN,       // p_24
    DP_SWH_FAN,       // p_25
    DP_ECONO,         // e_3003/p_24
    DP_COMFORT,       // e_3003/p_1D
    DP_ROOM,          // e_A00B/p_01, LE signed whole degrees
    DP_HUMIDITY,      // e_A00B/p_02
    DP_MODEL,         // e_A001/p_01, hex ASCII
    DP_OUTDOOR,       // outdoor e_1003/e_A00D/p_01, LE signed half degrees
    DP_COMP_FLAG,     // outdoor e_2006/p_01
    DP_COMP_HZ,       // outdoor e_2006/p_04, LE
    DP_POWER_METER,   // outdoor e_A005/p_01, 3-byte LE count of md.st steps
    DP_ENERGY_METER,  // outdoor e_A005/p_05, kWh: 3-byte LE count of md.st steps, back to 0 past md.mx
    DP_COUNT
} dsiot_prop_t;

#define DSIOT_PV_LEN 24

// The last known values. A reply that carries a resource replaces all of
// that resource's values; one without it leaves them.
typedef struct {
    uint64_t have;                    // bit per dsiot_prop_t
    char pv[DP_COUNT][DSIOT_PV_LEN];
    char model[32];                   // DP_MODEL decoded
    bool indoor;                      // the indoor resource was read
    bool outdoor;                     // the outdoor resource was read
} dsiot_status_t;

#define DSIOT_HAS(st, prop) (((st)->have >> (prop)) & 1u)

typedef struct {
    bool ok;
    char mac[13];
    char ver[24];                     // as reported, e.g. "3_12_3"
    char name[64];
    char type[24];                    // dev_i type
    char enlv[16];                    // adp_i enlv
    int en_ipower;                    // adp_i func/en_ipower; -1 unknown
    int is_multi;                     // dev_i; -1 unknown
    int n_inu;                        // dev_i; -1 unknown
    bool tmdf_known;
    int tmdf;                         // adp_d timz/tmdf: the unit's offset from UTC, minutes
} dsiot_info_t;

// Metadata, read once. Unknown parts keep the permissive defaults the
// reference behaviour uses (every mode, swing where the property exists).
typedef struct {
    bool indoor;                      // indoor metadata read
    bool outdoor;                     // outdoor metadata read
    bool mode_mask_known;
    uint32_t mode_mask;               // bit n = mode code n accepted
    bool sp_known[3];                 // cool, heat, auto
    float sp_min[3];
    float sp_max[3];
    uint16_t swing_md;                // bit per swing property (DP_SWV_COOL..): md present
    uint16_t swing_ok;                // bit per swing property: md accepts swing (0x0F)
    bool power_step_known;
    float power_step;                 // W per count
    bool energy_step_known;
    float energy_step;                // kWh per count
    uint32_t energy_max;              // the meter's highest count (md.mx); more is no reading
} dsiot_md_t;

// The adapter's energy history (DSIOT_REQ_HISTORY), by the unit's own
// calendar. Days come in 100 Wh steps; months in whole kWh, cut down.
#define DSIOT_HIST_DAYS 14
typedef struct {
    bool week;                        // week_power read
    int n_days;
    float day_wh[DSIOT_HIST_DAYS];    // the 14 days to today, oldest first: datas2, then datas
    bool year;                        // year_power read
    int n_months;                     // this_year's entries
    float month_kwh[12];              // January first
} dsiot_hist_t;

// This month's sum of days, kept between reads (zero it to start).
typedef struct {
    int month;                        // 1-12, 0 none yet
    float days_wh;                    // the largest sum of the month's days seen, or NAN
} dsiot_month_t;

void dsiot_status_init(dsiot_status_t *st);
void dsiot_info_init(dsiot_info_t *info);
void dsiot_md_init(dsiot_md_t *md);

// The response for `fr` in a multireq reply, and its rsc (-1 when absent).
bool dsiot_response(dj_t root, const char *fr, dj_t *resp);
int dsiot_rsc(dj_t root, const char *fr);

// The leaf node at a '/'-separated pn path below a response's pc; each
// segment must match at its own level. Only nodes with "pv" count.
bool dsiot_node(dj_t resp, const char *path, dj_t *node);

// Readers. Each returns false when the reply has none of what it reads.
bool dsiot_parse_status(const char *json, size_t len, dsiot_status_t *st);
bool dsiot_parse_info(const char *json, size_t len, dsiot_info_t *info);
bool dsiot_parse_md(const char *json, size_t len, dsiot_md_t *md);

// Value decoders (exposed for tests). NAN when not decodable.
float dsiot_decode_signed_le(const char *hex);
float dsiot_decode_setpoint(const char *hex);
float dsiot_decode_step(long st);
bool dsiot_mx_allows(const char *mx, unsigned code);

// Read DSIOT_REQ_HISTORY's reply. False when it carries neither part.
bool dsiot_parse_history(const char *json, size_t len, dsiot_hist_t *h);
// Today's use, Wh, or NAN.
float dsiot_history_today(const dsiot_hist_t *h);
// This month's use, Wh, or NAN without the date. `mon` and `mday` are the
// date of the history (1-based, 0 unknown). The month's whole kWh are its
// slot in this_year; until the 14th the days since the 1st are all in the
// list too, and their sum counts when it is more. That sum is kept in `m`
// for the rest of the month, since the whole kWh can fall short of it.
float dsiot_history_month(const dsiot_hist_t *h, int mon, int mday, dsiot_month_t *m);

// Whether a new read still shows the day of the one before: its days are
// the old ones, today's grown at most. A list that moved on by a day, or
// that can't tell (days of nothing), isn't.
bool dsiot_history_same_day(const dsiot_hist_t *old, const dsiot_hist_t *cur);
// The energy meter's reading, Wh, or NAN.
double dsiot_energy_meter_wh(const dsiot_status_t *st, const dsiot_md_t *md);

// Fill the brand-neutral state and capabilities; a unit marked as cooling
// only offers no Heat or Auto, and its limits are those of its cooling.
void dsiot_fill(const dsiot_status_t *st, const dsiot_info_t *info, const dsiot_md_t *md, bool cool_only,
                kb_state_t *state, kb_caps_t *caps);

// ---- Writes ----------------------------------------------------------------------

#define DSIOT_WRITE_MAX 12

typedef struct {
    uint8_t n;
    uint8_t prop[DSIOT_WRITE_MAX];
    char pv[DSIOT_WRITE_MAX][DSIOT_PV_LEN];
} dsiot_write_t;

// A change becomes up to three writes, each its own request, shaped like
// the ones verified on hardware: settings (p_2D "02" plus e_3001
// properties), power (p_2D plus e_A002), and features (e_3003 alone).
typedef struct {
    dsiot_write_t settings;
    dsiot_write_t power;
    dsiot_write_t features;
    bool power_first;                 // switching off: before the settings
} dsiot_plan_t;

// Plan a change against the last status. Properties the unit lacks are
// never written. Returns 0 with the plan (`why` then names anything left
// out), or -1 when nothing of the change can be written (`why` says why).
int dsiot_plan(const dsiot_status_t *st, const dsiot_md_t *md, const kb_state_t *cur, const kb_change_t *chg,
               dsiot_plan_t *plan, char *why, size_t why_len);

// The request body of one write; its length, or -1 when it does not fit.
int dsiot_write_json(const dsiot_write_t *w, char *out, size_t cap);

// Put an acknowledged write's values into the status.
void dsiot_write_commit(dsiot_status_t *st, const dsiot_write_t *w);

// Only an explicit code outside 2xxx is a refusal: 2004 = changed,
// 4000 = refused. A reply without rsc counts as accepted.
bool dsiot_rsc_refused(int rsc);

#ifdef __cplusplus
}
#endif
