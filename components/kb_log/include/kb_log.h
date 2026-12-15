// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_log: the last 64 KB of log lines in RAM, for the Logs page and bug
// reports. It hooks the ESP-IDF log output, so every ESP_LOGx line lands
// here as well as on the serial port. Lines are English; tags in use are
// listed in docs/settings-page.md#logs.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t seq;        // increases by one per line, never reused while running
    int64_t epoch;       // Unix time when logged, 0 when the clock was not set
    uint32_t uptime_s;   // seconds since start when logged
    char level;          // 'I', 'W' or 'E'
    const char *tag;
    const char *msg;     // without a trailing newline
} kb_log_line_t;

// Allocate the buffer and hook the ESP-IDF log output. Call as early as
// possible in app_main.
void kb_log_init(void);

// Return false from the callback to stop.
typedef bool (*kb_log_visit_cb)(const kb_log_line_t *line, void *ctx);

// Newest first.
void kb_log_foreach_newest(kb_log_visit_cb cb, void *ctx);

// Lines with seq greater than `after`, oldest first.
void kb_log_since(uint32_t after, kb_log_visit_cb cb, void *ctx);

uint32_t kb_log_last_seq(void);

// `notify` runs (in the logging task, so it must be quick and must not
// log) whenever a line was added. One subscriber: the web UI's push task.
void kb_log_set_notify(void (*notify)(void *ctx), void *ctx);

// "HH:MM:SS" in the bridge's time zone once the clock is set, else uptime.
void kb_log_format_time(const kb_log_line_t *line, char out[9]);

#ifdef __cplusplus
}
#endif
