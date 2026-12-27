// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_ota: firmware updates from GitHub Releases or an uploaded file,
// signature and chip checks, the post-update self-test and rollback
// (docs/firmware-update.md).

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KB_OTA_IDLE = 0,
    KB_OTA_DOWNLOAD,
    KB_OTA_UPLOAD,
    KB_OTA_VERIFY,
    KB_OTA_RESTART,
    KB_OTA_CONFIRM, // a new image runs and the self-test has not passed yet
    KB_OTA_DONE,
    KB_OTA_REJECTED,
} kb_ota_phase_t;

// Early in boot: notes whether this image is still on trial, and what ran before.
void kb_ota_boot(void);
// Once the network and the units are running: starts the self-test
// when this image is on trial.
void kb_ota_self_test_start(void);
// This image is on trial and its self-test hasn't passed yet.
bool kb_ota_on_trial(void);

const char *kb_ota_chip_name(void);   // "ESP32", "ESP32-S3", "ESP32-C6"
const char *kb_ota_chip_slug(void);   // "esp32", "esp32s3", "esp32c6"
const char *kb_ota_build_name(void);  // "esp32-4mb", or the chip slug
const char *kb_ota_version(void);
const char *kb_ota_channel(void);     // "stable" or "beta", the chosen channel
// Whether the project signed the running image: 1 yes, 0 no, -1 when there
// was no memory to check it (ask again later). The first call reads the
// whole image, about a second; keep it off the web server's task.
int kb_ota_official(void);

cJSON *kb_ota_firmware_json(void);    // GET /api/firmware
cJSON *kb_ota_progress_json(void);    // "ota" in /api/firmware and the event
cJSON *kb_ota_bridge_json(void);      // "firmware" in /api/bridge

// Asks the channel's release source for the latest release. Blocking
// (a few seconds).
esp_err_t kb_ota_check(cJSON **result);
// Looks for a new version once a day from now on, when the bridge has the
// memory to spare for it.
void kb_ota_look_start(void);
// The version the last check found that can be installed as an update, ""
// without one. The listener hears of every change.
void kb_ota_update(char *out, size_t len);
// Downloads and installs the latest release in the background. version,
// when not NULL, is the release the person read the notes of: when the
// channel's latest is another one (the channel changed, or a release came
// out since the check), nothing starts and ESP_ERR_INVALID_VERSION says so.
esp_err_t kb_ota_install_latest(const char *version);

// An uploaded image, streamed in. err gets the stable error code.
esp_err_t kb_ota_upload_begin(size_t size, char *err, size_t err_len);
esp_err_t kb_ota_upload_write(const void *data, size_t len, char *err, size_t err_len);
esp_err_t kb_ota_upload_end(char *err, size_t err_len); // then the bridge restarts
void kb_ota_upload_abort(void);

bool kb_ota_busy(void);
// Stores the update channel ("stable", or "beta" when the build offers it).
// ESP_ERR_NOT_SUPPORTED for one it doesn't, ESP_ERR_INVALID_STATE while busy.
esp_err_t kb_ota_set_channel(const char *id);
// Official Versions Only: images that the project didn't sign are refused.
// On from the start, off in a build with an update server of its own. ESP_ERR_INVALID_STATE while busy.
esp_err_t kb_ota_set_signed_only(bool on);

typedef void (*kb_ota_listener_t)(void *ctx);
void kb_ota_set_listener(kb_ota_listener_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
