// SPDX-License-Identifier: GPL-3.0-or-later
//
// Update rules with no ESP-IDF dependency, host-tested in
// test/host/test_ota_rules.c.

#pragma once

#include <stdbool.h>
#include <stddef.h>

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
