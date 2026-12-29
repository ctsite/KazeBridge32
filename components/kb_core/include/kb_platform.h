// SPDX-License-Identifier: GPL-3.0-or-later
//
// The smart-home platforms (HomeKit, Matter). At most one runs: the one
// chosen in settings, read at boot, or none when the person turned them
// off. main registers the platforms the image
// carries; the web UI and others reach them only through this interface.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KB_PAIRINGS_MAX 8

// One Matter fabric: the ecosystem that commissioned the bridge.
typedef struct {
    uint8_t id;          // fabric index
    uint16_t vendor_id;  // the commissioner's vendor ID
    char label[33];      // the label it gave the fabric; may be empty
} kb_pairing_entry_t;

typedef struct {
    char code[24];       // HomeKit "XXX-XX-XXX", or the Matter manual code "XXXX-XXX-XXXX"
    char setup_uri[48];  // "X-HM://…" or "MT:…"
    bool factory;        // the codes come from the factory data
    bool paired;
    int controllers;     // HomeKit controllers, or Matter ecosystems (kb_matter)
    int n_list;          // Matter lists its fabrics; HomeKit lists none
    kb_pairing_entry_t list[KB_PAIRINGS_MAX];
} kb_pairing_t;

typedef struct {
    const char *id;      // "homekit", "matter"
    esp_err_t (*start)(void);
    esp_err_t (*pairing)(kb_pairing_t *out);
    int (*controllers)(void);
    // Removes the pairing with an id from the list (ESP_ERR_NOT_FOUND when
    // there is none, ESP_ERR_NOT_SUPPORTED when the platform lists none), or
    // with id -1 every pairing (HomeKit controllers or Matter fabrics), so
    // the bridge can be added again from scratch. *removed is how many went;
    // *restarts is set when the bridge restarts to finish (HomeKit).
    esp_err_t (*unpair)(int id, int *removed, bool *restarts);
    // Internal RAM the platform takes when it starts, and for each unit it
    // bridges. kb_core keeps this much free for it while adding units.
    uint32_t mem_base;
    uint32_t mem_per_unit;
    // The kinds of unit it shows, KB_KIND_BIT(kind) each; 0 = every kind.
    // Units of other kinds stay on the bridge, and the page says why they
    // don't appear in the home app (`platform_kinds` in GET /api/info).
    uint32_t kinds;
    // The parts beside a unit (KB_SHOW_*) it shows; 0 = every part. Of
    // those, the ones it shows only once the person turned them on, and
    // for how many units at most (0 = no limit): Matter makes each such
    // part a device of its own, from endpoints kept apart from the units'.
    uint32_t parts;
    uint32_t parts_opt_in;
    int parts_max;
} kb_platform_t;

#define KB_KIND_BIT(kind) (1u << (unsigned)(kind))

static inline bool kb_platform_shows(const kb_platform_t *p, kb_kind_t kind)
{
    return !p || !p->kinds || (p->kinds & KB_KIND_BIT(kind)) != 0;
}

// The parts a platform shows beside a unit, from the unit's kind, its
// capabilities and the person's choices (kb_show_effective).
static inline uint32_t kb_platform_parts(const kb_platform_t *p, kb_kind_t kind, const kb_caps_t *caps, uint32_t on,
                                         uint32_t off)
{
    uint32_t s = kb_show_effective(kind, caps, on, off);
    if (p && p->parts) {
        s &= p->parts;
    }
    return p ? s & ~(p->parts_opt_in & ~on) : s;
}

esp_err_t kb_platform_register(const kb_platform_t *platform);
int kb_platform_count(void);
const kb_platform_t *kb_platform_get(int index);
const kb_platform_t *kb_platform_find(const char *id);

// The choice of having no platform: the units are controlled from the web
// UI, and over MQTT when that is on. Nothing of a platform starts, and its
// pairings stay stored for when it is turned on again.
#define KB_PLATFORM_OFF "off"

// The platform chosen, or the image's only one, which counts as chosen;
// NULL before a choice is made and while turned off.
const char *kb_platform_chosen(void);
bool kb_platform_off(void);
// The choice as the API tells it: a platform's id, "off", or NULL.
const char *kb_platform_choice(void);
bool kb_platform_stored(void); // the choice is in the settings, not only implied
esp_err_t kb_platform_choose(const char *id); // KB_PLATFORM_OFF too; NULL clears the choice

// Start the chosen platform; does nothing when one already runs.
esp_err_t kb_platform_start(void);
const kb_platform_t *kb_platform_active(void);

#ifdef __cplusplus
}
#endif
