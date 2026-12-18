// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_mqtt_rules.h"

#include <stdio.h>
#include <string.h>

bool mqr_name_ok(const char *s, size_t max)
{
    if (!s) {
        return false;
    }
    size_t n = strlen(s);
    if (n == 0 || n > max) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

const char *mqr_prefix(const char *stored)
{
    return mqr_name_ok(stored, MQR_PREFIX_MAX) ? stored : "kaze";
}

void mqr_topic(const char *stored, const char *prefix, const char *bridge_id, char *out, size_t len)
{
    if (mqr_name_ok(stored, MQR_TOPIC_MAX)) {
        snprintf(out, len, "%s", stored);
    } else {
        snprintf(out, len, "%s_%s", mqr_prefix(prefix), bridge_id ? bridge_id : "");
    }
}

bool mqr_split_cmnd(const char *topic, const char *device, char *unit, size_t unit_len, const char **cmd)
{
    if (!topic || !device || !device[0] || strncmp(topic, "cmnd/", 5) != 0) {
        return false;
    }
    const char *p = topic + 5;
    size_t dn = strlen(device);
    if (strncmp(p, device, dn) != 0 || p[dn] != '/') {
        return false;
    }
    p += dn + 1;
    const char *slash = strchr(p, '/');
    if (!slash || slash == p || !slash[1] || strchr(slash + 1, '/')) {
        return false;
    }
    size_t un = (size_t)(slash - p);
    if (un >= unit_len) {
        return false;
    }
    memcpy(unit, p, un);
    unit[un] = '\0';
    *cmd = slash + 1;
    return true;
}
