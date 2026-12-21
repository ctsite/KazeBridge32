// SPDX-License-Identifier: GPL-3.0-or-later
//
// Log ring buffer. Each ESP-IDF log line ("I (1234) tag: message") is
// parsed and stored as a record:
//
//   u16 len | u8 level | u8 tag_len | u32 seq | u32 uptime_s | u32 epoch |
//   tag bytes | message bytes | u16 len
//
// Records may wrap around the end of the buffer. The trailing length lets
// readers walk backwards from the newest line. The oldest records are
// dropped to make room.
//
// The buffer is 64 KB in PSRAM, and 16 KB of internal RAM without it: a
// classic ESP32 without PSRAM needs the rest for its units and the
// HomeKit or Matter stack.

#include "kb_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define BUF_PSRAM (64 * 1024)
#define BUF_INTERNAL (16 * 1024)
#define HDR_LEN 16
#define FTR_LEN 2
#define MAX_TAG 15
#define MAX_MSG 300
#define LINE_BUF 384

static uint8_t *s_buf;
static size_t s_size;      // bytes in the buffer
static size_t s_head;      // where the next record starts
static size_t s_tail;      // the oldest record
static size_t s_used;      // bytes in use
static uint32_t s_seq;     // seq of the newest record
static uint32_t s_count;
static SemaphoreHandle_t s_lock;
static vprintf_like_t s_prev_vprintf;
static void (*s_notify)(void *);
static void *s_notify_ctx;
static TaskHandle_t s_writer; // task currently inside the hook (re-entry guard)
static char s_line[LINE_BUF];

static void ring_write(size_t off, const void *src, size_t n)
{
    const uint8_t *p = src;
    size_t first = s_size - off;
    if (first >= n) {
        memcpy(s_buf + off, p, n);
    } else {
        memcpy(s_buf + off, p, first);
        memcpy(s_buf, p + first, n - first);
    }
}

static void ring_read(size_t off, void *dst, size_t n)
{
    uint8_t *p = dst;
    off %= s_size;
    size_t first = s_size - off;
    if (first >= n) {
        memcpy(p, s_buf + off, n);
    } else {
        memcpy(p, s_buf + off, first);
        memcpy(p + first, s_buf, n - first);
    }
}

static uint16_t ring_u16(size_t off)
{
    uint16_t v;
    ring_read(off, &v, sizeof(v));
    return v;
}

static void drop_oldest(void)
{
    uint16_t len = ring_u16(s_tail);
    s_tail = (s_tail + len) % s_size;
    s_used -= len;
    s_count--;
}

// Cut a string at `max` bytes without splitting a UTF-8 sequence.
static size_t utf8_cut(const char *s, size_t len, size_t max)
{
    if (len <= max) {
        return len;
    }
    size_t n = max;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) {
        n--;
    }
    return n;
}

static void store(char level, const char *tag, size_t tag_len, const char *msg, size_t msg_len)
{
    tag_len = utf8_cut(tag, tag_len, MAX_TAG);
    msg_len = utf8_cut(msg, msg_len, MAX_MSG);
    uint16_t len = (uint16_t)(HDR_LEN + tag_len + msg_len + FTR_LEN);
    while (s_used + len > s_size && s_count > 0) {
        drop_oldest();
    }
    struct timeval tv;
    gettimeofday(&tv, NULL);
    uint8_t hdr[HDR_LEN];
    uint32_t seq = s_seq + 1;
    uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    uint32_t epoch = tv.tv_sec > 1600000000 ? (uint32_t)tv.tv_sec : 0;
    memcpy(hdr, &len, 2);
    hdr[2] = (uint8_t)level;
    hdr[3] = (uint8_t)tag_len;
    memcpy(hdr + 4, &seq, 4);
    memcpy(hdr + 8, &up, 4);
    memcpy(hdr + 12, &epoch, 4);
    size_t off = s_head;
    ring_write(off, hdr, HDR_LEN);
    off = (off + HDR_LEN) % s_size;
    ring_write(off, tag, tag_len);
    off = (off + tag_len) % s_size;
    ring_write(off, msg, msg_len);
    off = (off + msg_len) % s_size;
    ring_write(off, &len, 2);
    s_head = (s_head + len) % s_size;
    s_used += len;
    s_count++;
    s_seq = seq;
}

// Parse "I (1234) tag: message\n". Anything else is kept as an info line
// with tag "-".
static void capture(const char *line)
{
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
        n--;
    }
    if (n == 0) {
        return;
    }
    char level = 'I';
    const char *tag = "-";
    size_t tag_len = 1;
    const char *msg = line;
    size_t msg_len = n;
    if (n > 4 && (line[0] == 'I' || line[0] == 'W' || line[0] == 'E' || line[0] == 'D' || line[0] == 'V') &&
        line[1] == ' ' && line[2] == '(') {
        const char *p = memchr(line, ')', n);
        if (p && p + 2 < line + n && p[1] == ' ') {
            const char *t = p + 2;
            const char *colon = memchr(t, ':', (size_t)(line + n - t));
            if (colon && colon + 1 <= line + n) {
                level = (line[0] == 'W' || line[0] == 'E') ? line[0] : 'I';
                tag = t;
                tag_len = (size_t)(colon - t);
                msg = colon + 1;
                if (msg < line + n && *msg == ' ') {
                    msg++;
                }
                msg_len = (size_t)(line + n - msg);
            }
        }
    }
    store(level, tag, tag_len, msg, msg_len);
}

// A line may arrive in pieces: the Wi-Fi driver writes the prefix
// ("W (123) wifi:") and the message in two calls. A prefix with nothing
// after its tag is held until the same task writes the message; a prefixed
// line from that task drops it. Other pieces stay lines of their own, as
// Matter's are (it writes its prefix and line break around the hook).
static char s_part[LINE_BUF];
static size_t s_part_len;
static TaskHandle_t s_part_task;

static bool has_prefix(const char *s)
{
    return s[0] && strchr("IWEDV", s[0]) && s[1] == ' ' && s[2] == '(';
}

// "W (123) wifi:", nothing but spaces and line breaks after the tag's colon.
static bool prefix_only(const char *s)
{
    const char *p = has_prefix(s) ? strstr(s, ") ") : NULL;
    p = p ? strchr(p + 2, ':') : NULL;
    if (!p) {
        return false;
    }
    for (p++; *p; p++) {
        if (*p != ' ' && *p != '\r' && *p != '\n') {
            return false;
        }
    }
    return true;
}

static void assemble(TaskHandle_t self, const char *piece)
{
    size_t n = strlen(piece);
    if (!n) {
        return;
    }
    if (s_part_len && s_part_task == self && !has_prefix(piece)) {
        while (s_part_len > 0 && (s_part[s_part_len - 1] == '\n' || s_part[s_part_len - 1] == '\r')) {
            s_part_len--;
        }
        size_t room = sizeof(s_part) - 1 - s_part_len;
        memcpy(s_part + s_part_len, piece, n < room ? n : room);
        s_part[s_part_len + (n < room ? n : room)] = '\0';
        s_part_len = 0;
        capture(s_part);
        return;
    }
    if (s_part_task == self) {
        s_part_len = 0;
    }
    if (prefix_only(piece) && n < sizeof(s_part)) {
        memcpy(s_part, piece, n + 1);
        s_part_len = n;
        s_part_task = self;
        return;
    }
    capture(piece);
}

static int hook_vprintf(const char *fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int ret = s_prev_vprintf ? s_prev_vprintf(fmt, args) : vprintf(fmt, args);

    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    if (!s_buf || s_writer == self || xPortInIsrContext()) {
        va_end(copy);
        return ret;
    }
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        va_end(copy);
        return ret;
    }
    s_writer = self;
    vsnprintf(s_line, sizeof(s_line), fmt, copy);
    assemble(self, s_line);
    s_writer = NULL;
    xSemaphoreGive(s_lock);
    va_end(copy);

    void (*notify)(void *) = s_notify;
    if (notify) {
        notify(s_notify_ctx);
    }
    return ret;
}

void kb_log_init(void)
{
    if (s_buf) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
#if CONFIG_SPIRAM
    s_size = BUF_PSRAM;
    s_buf = heap_caps_malloc(s_size, MALLOC_CAP_SPIRAM);
#endif
    if (!s_buf) {
        s_size = BUF_INTERNAL;
        s_buf = malloc(s_size);
    }
    if (!s_buf) {
        ESP_LOGE("boot", "No memory for the log buffer");
        return;
    }
    s_prev_vprintf = esp_log_set_vprintf(hook_vprintf);
}

static void read_line(size_t off, kb_log_line_t *line, char *text, size_t text_len)
{
    uint8_t hdr[HDR_LEN];
    ring_read(off, hdr, HDR_LEN);
    uint16_t len;
    memcpy(&len, hdr, 2);
    size_t tag_len = hdr[3];
    size_t msg_len = len - HDR_LEN - FTR_LEN - tag_len;
    line->level = (char)hdr[2];
    memcpy(&line->seq, hdr + 4, 4);
    uint32_t up, epoch;
    memcpy(&up, hdr + 8, 4);
    memcpy(&epoch, hdr + 12, 4);
    line->uptime_s = up;
    line->epoch = epoch;
    // text = tag \0 msg \0
    if (tag_len + msg_len + 2 > text_len) {
        msg_len = text_len - tag_len - 2;
    }
    ring_read(off + HDR_LEN, text, tag_len);
    text[tag_len] = '\0';
    ring_read(off + HDR_LEN + tag_len, text + tag_len + 1, msg_len);
    text[tag_len + 1 + msg_len] = '\0';
    line->tag = text;
    line->msg = text + tag_len + 1;
}

void kb_log_foreach_newest(kb_log_visit_cb cb, void *ctx)
{
    if (!s_buf) {
        return;
    }
    char *text = malloc(MAX_TAG + MAX_MSG + 4);
    if (!text) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    TaskHandle_t self = xTaskGetCurrentTaskHandle();
    s_writer = self; // a callback that logs must not deadlock
    size_t off = s_head;
    for (uint32_t i = 0; i < s_count; i++) {
        uint16_t len = ring_u16((off + s_size - FTR_LEN) % s_size);
        off = (off + s_size - len) % s_size;
        kb_log_line_t line;
        read_line(off, &line, text, MAX_TAG + MAX_MSG + 4);
        if (!cb(&line, ctx)) {
            break;
        }
    }
    s_writer = NULL;
    xSemaphoreGive(s_lock);
    free(text);
}

void kb_log_since(uint32_t after, kb_log_visit_cb cb, void *ctx)
{
    if (!s_buf) {
        return;
    }
    char *text = malloc(MAX_TAG + MAX_MSG + 4);
    if (!text) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_writer = xTaskGetCurrentTaskHandle();
    // Walk back to the first line after `after`, then forwards.
    size_t off = s_head;
    uint32_t n = 0;
    uint32_t newer = s_seq > after ? s_seq - after : 0;
    if (newer > s_count) {
        newer = s_count;
    }
    while (n < newer) {
        uint16_t len = ring_u16((off + s_size - FTR_LEN) % s_size);
        off = (off + s_size - len) % s_size;
        n++;
    }
    for (uint32_t i = 0; i < n; i++) {
        kb_log_line_t line;
        uint16_t len = ring_u16(off);
        read_line(off, &line, text, MAX_TAG + MAX_MSG + 4);
        off = (off + len) % s_size;
        if (!cb(&line, ctx)) {
            break;
        }
    }
    s_writer = NULL;
    xSemaphoreGive(s_lock);
    free(text);
}

uint32_t kb_log_last_seq(void)
{
    return s_seq;
}

void kb_log_set_notify(void (*notify)(void *ctx), void *ctx)
{
    s_notify_ctx = ctx;
    s_notify = notify;
}

void kb_log_format_time(const kb_log_line_t *line, char out[9])
{
    if (line->epoch) {
        time_t t = (time_t)line->epoch;
        struct tm tm;
        localtime_r(&t, &tm);
        snprintf(out, 9, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    } else {
        uint32_t s = line->uptime_s;
        snprintf(out, 9, "%02u:%02u:%02u", (unsigned)((s / 3600) % 100), (unsigned)((s / 60) % 60),
                 (unsigned)(s % 60));
    }
}
