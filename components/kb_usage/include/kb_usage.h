// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_usage: anonymous usage statistics, sent once a day only after the
// person chose Share (docs/usage-statistics.md). Until then, and with
// sharing off, nothing leaves the bridge and no number exists for it.

#pragma once

#include <stdbool.h>

#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Last in start-up. Finds out in the background whether the project signed
// this image, which a report says. Builds with an empty KB_USAGE_URL don't
// have the feature.
void kb_usage_start(void);

// "usage" in GET /api/info: {"share", "seen"}, or {"ready": false} until
// the image is checked; NULL when this image doesn't have the feature.
cJSON *kb_usage_info_json(void);

// GET /api/usage: the choice, and the report the bridge would send now.
// NULL when the feature isn't there (yet).
cJSON *kb_usage_json(void);

// share: 1 or 0, or -1 to leave the choice as it is. seen: the page has
// asked. ESP_ERR_NOT_SUPPORTED when the feature isn't there.
esp_err_t kb_usage_set(int share, bool seen);

#ifdef __cplusplus
}
#endif
