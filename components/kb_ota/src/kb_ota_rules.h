// SPDX-License-Identifier: GPL-3.0-or-later
//
// Update rules with no ESP-IDF dependency, host-tested in
// test/host/test_ota_rules.c.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The channel a stored choice reads: "beta" only when it was chosen and
// the build offers it, else "stable". A choice the build doesn't offer
// is kept in the settings, for a build that does.
const char *otar_channel(const char *stored, bool beta_offered);

// Whether a channel id may be chosen on this build.
bool otar_channel_offered(const char *id, bool beta_offered);

// The Firmware page's "Update source" for a release URL:
// "github.com/<owner>/<repo>" for GitHub (its API or a release download),
// else the host and folder, without the scheme, a query or the file name
// ("kazebridge32.ctsite.cc/firmware" for .../firmware/release.json).
void otar_source_name(const char *url, char *out, size_t len);

// The two boot records take turns: the one with the highest valid sequence
// number is active, and that number says which slot starts. Which record
// (0 or 1) to write so that `slot` of `slots` starts next, and the number
// for it. `active` is the active record, -1 without one, `active_seq` its
// number. The active record is only written when it names that slot
// already, so the record of the version running stays.
int otar_next_record(int active, uint32_t active_seq, int slot, int slots, uint32_t *seq);

// Whether the channel's version may be installed. An update must be newer
// than the running version. A bridge that runs somebody's own build may
// always go back to an official version, whatever its number: `own` says
// that it does, `official` that the channel is the project's.
typedef enum {
    OTAR_NONE = 0,
    OTAR_UPDATE,
    OTAR_BACK,
} otar_offer_t;
otar_offer_t otar_offer(bool newer, bool own, bool official);

// The daily look for a new version: how many seconds to wait, 0 to look
// now. `answered_s` is the uptime at the channel's last answer, whoever
// asked for it, -1 without one; `ready` says that nothing speaks against a
// connection at this moment.
#define OTAR_LOOK_EVERY (24 * 3600)
#define OTAR_LOOK_LATER (15 * 60)
int64_t otar_look_in(int64_t now_s, int64_t answered_s, bool ready);

// Official Versions Only: `any` is the stored choice (1 off, 0 on, -1 none)
// and `official` says whether this build updates from the project's server.
// Without a choice the switch is on, and off in a build for a server of its
// own, whose images it would refuse.
bool otar_signed_only(int any, bool official);
