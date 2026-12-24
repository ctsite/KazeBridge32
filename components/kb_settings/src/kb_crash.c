// SPDX-License-Identifier: GPL-3.0-or-later
// What a crash leaves behind. The panic text goes to the serial port only
// and the log is lost with the RAM, so a bridge without a cable would tell
// nothing but "crash". The panic handler notes the task, the reason and the
// addresses in RTC memory, which the restart keeps; the next start reads
// them once.

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_private/panic_internal.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_settings.h"
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ARCH_XTENSA
#include "esp_cpu_utils.h"
#include "esp_debug_helpers.h"
#include "xtensa_context.h"
#endif

#define MAGIC 0x4b42c0deu

extern bool g_panic_abort; // esp_system: abort() and failed checks, with their text
extern char *g_panic_abort_details;

static RTC_NOINIT_ATTR struct {
    uint32_t magic;
    uint32_t check; // ~magic, as RTC memory holds anything after a power-on
    kb_crash_t c;
} s_left;

static kb_crash_t s_crash;
static bool s_have;

void __real_esp_panic_handler(panic_info_t *info);

void __wrap_esp_panic_handler(panic_info_t *info)
{
    // Plain copies first: what follows can fault if memory is damaged, and
    // these are then still kept.
    kb_crash_t *c = &s_left.c;
    s_left.magic = 0;
    memset(c, 0, sizeof(*c));
    c->pc = (uint32_t)(uintptr_t)info->addr;
    c->core = (uint8_t)info->core;
    c->uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    const char *why = g_panic_abort ? g_panic_abort_details : info->reason;
    strlcpy(c->why, why ? why : "abort", sizeof(c->why));
    s_left.check = ~MAGIC;
    s_left.magic = MAGIC;
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    strlcpy(c->task, t ? pcTaskGetName(t) : "none", sizeof(c->task));
#if CONFIG_IDF_TARGET_ARCH_XTENSA
    if (info->frame) {
        const XtExcFrame *f = info->frame;
        esp_backtrace_frame_t b = {.pc = (uint32_t)f->pc, .sp = (uint32_t)f->a1, .next_pc = (uint32_t)f->a0,
                                   .exc_frame = f};
        for (int i = 0; i < KB_CRASH_TRACE; i++) {
            c->trace[i] = esp_cpu_process_stack_pc(b.pc);
            if (!b.next_pc || !esp_backtrace_get_next_frame(&b)) {
                break;
            }
        }
    }
#endif
    __real_esp_panic_handler(info);
}

void kb_crash_init(void)
{
    if (s_left.magic == MAGIC && s_left.check == ~MAGIC) {
        s_crash = s_left.c;
        s_crash.task[sizeof(s_crash.task) - 1] = '\0';
        s_crash.why[sizeof(s_crash.why) - 1] = '\0';
        s_have = true;
    }
    s_left.magic = 0;
}

const kb_crash_t *kb_sys_crash(void)
{
    return s_have ? &s_crash : NULL;
}

void kb_sys_crash_trace(char *out, size_t len)
{
    size_t n = 0;
    out[0] = '\0';
    for (int i = 0; s_have && i < KB_CRASH_TRACE && s_crash.trace[i] && n < len; i++) {
        n += (size_t)snprintf(out + n, len - n, "%s0x%08lx", i ? " " : "", (unsigned long)s_crash.trace[i]);
    }
}
