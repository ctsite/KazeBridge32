// SPDX-License-Identifier: GPL-3.0-or-later
//
// The image in a slot: whether it is whole, whether the project signed it,
// and choosing the slot for the next start.
//
// ESP-IDF's own checks can't answer the second question for every build.
// They trust the key of the running image, so a build without a signature,
// or with somebody's own, would refuse official releases; and they refuse
// to start or go back to an unsigned image. So the project's public key is
// part of every build (config/certs/) and is the only one that counts here
// (docs/firmware-update.md#official-versions-only).

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "esp_partition.h"

typedef enum {
    SLOT_OFFICIAL = 0,  // whole and signed by the project
    SLOT_UNSIGNED,      // whole, without a signature
    SLOT_BAD_SIGNATURE, // whole, but the signature isn't the project's or doesn't match
    SLOT_DAMAGED,       // not whole: its own checksum doesn't match
    SLOT_UNCHECKED,     // whole, but no memory (or no flash) to check the signature
} slot_image_t;

// What `size` bytes written to the start of a slot are. Reads all of them,
// which takes a moment.
slot_image_t slot_inspect(const esp_partition_t *part, size_t size);

// Starts the slot's image next time, on trial: a start that doesn't end in
// a passed self-test goes back to the version running now. The caller has
// inspected the image.
esp_err_t slot_select(const esp_partition_t *part);

// From an image on trial, back to the version before it. Returns only when
// there is none to go back to.
void slot_go_back(void);
