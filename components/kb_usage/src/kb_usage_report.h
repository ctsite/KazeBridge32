// SPDX-License-Identifier: GPL-3.0-or-later
//
// What a usage report holds and when one is due. No ESP-IDF headers here,
// so test/host/ covers all of it (docs/usage-statistics.md).

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_restarts.h"

#define USAGE_SCHEMA 1
#define USAGE_GROUPS_MAX 23 // with the relay's two events for the bridge, all that Analytics takes at once
#define USAGE_RESTARTS_MAX 999
#define USAGE_HOURS_MAX 99999
#define USAGE_BODY_MAX 4096  // what the relay takes
#define USAGE_ID_LEN 24      // two numbers of up to 10 digits and a dot
#define USAGE_VERSION_LEN 32

typedef enum {
    USAGE_NONE = 0,
    USAGE_FIRST,  // right after somebody chose to share
    USAGE_DAILY,
    USAGE_UPDATE, // another version runs than in the last report
} usage_kind_t;

const char *usage_kind_name(usage_kind_t kind); // "first", "daily", "update"

// ---- The report -------------------------------------------------------------

typedef struct {
    char brand[16]; // integration id
    const char *kind;
    int units;
    int cloud_units; // of those, reached through the maker's cloud
} usage_group_t;

typedef struct {
    const char *id; // "" when there is none: shown as null, never sent
    const char *firmware;     // as usage_version() gives it
    bool official;            // the running image has the project's signature
    const char *updated_from; // USAGE_UPDATE only
    const char *build;
    const char *channel;
    const char *edition;
    const char *platform; // NULL when none is chosen
    bool psram;
    bool paired;
    bool mqtt;
    int64_t uptime_s;
    kb_restarts_t restarts; // since the last report that told them
    int n_groups;
    usage_group_t groups[USAGE_GROUPS_MAX];
} usage_report_t;

// Counts one unit. All that is taken from it is its integration, its kind
// and whether it is reached through a cloud.
void usage_add_unit(usage_report_t *r, const char *brand, const char *kind, bool cloud);

// The report as the relay takes it; the groups are sorted here. NULL
// without memory.
cJSON *usage_report_json(usage_report_t *r, usage_kind_t kind);

// The version as a report gives it: 1.2.3 or 1.2.3-beta.4. Whatever a build
// of one's own adds to that is left out, since it may say whose it is; "0.0.0"
// when it doesn't begin like one.
void usage_version(const char *version, char out[USAGE_VERSION_LEN]);

// The random number a report carries, from two random values.
void usage_make_id(uint32_t a, uint32_t b, char out[USAGE_ID_LEN]);

// ---- When --------------------------------------------------------------------

#define USAGE_MAX_FAILURES 3 // connections that failed, per day

typedef struct {
    bool share;
    bool ready;             // online, no self-test and no update running
    const char *version;    // this image's
    const char *sent_version; // in the last report, "" when there was none
    int64_t sent_at;        // Unix time of the last first or daily report, 0 = not known
    int64_t sent_uptime_s;  // its uptime when this start sent it, -1 = none since the start
    int64_t now;            // Unix time, 0 while the clock isn't set
    int64_t uptime_s;
    int failures;           // since the day began
    bool refused;           // the relay refused a report today
} usage_when_t;

usage_kind_t usage_due(const usage_when_t *w);

// The day a report counts for; failures are counted per day too. Without a
// clock, days since the start, below zero so that they never match a date.
int64_t usage_day(int64_t now, int64_t uptime_s);

typedef enum {
    USAGE_SENT = 0,
    USAGE_REFUSED, // something is wrong with the report: not again today
    USAGE_FAILED,  // try again at the next check
} usage_result_t;

// status: the HTTP status, 0 without an answer.
usage_result_t usage_result(int status);

// The host of an address, for the page; "" when there is none.
void usage_host(const char *url, char *out, size_t len);

// Whether a yes given for this host covers reports to this address. It does
// for that host alone, whatever the port and the path. agreed may be NULL.
bool usage_covers(const char *agreed, const char *url);
