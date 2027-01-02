// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_core: the brand-neutral device layer and the single owner of unit
// state. HomeKit, Matter, MQTT and the web UI read units and send changes
// through this header only, never through an integration.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "kb_integration.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KB_MAX_UNITS CONFIG_KB_MAX_UNITS

typedef enum {
    KB_HEALTH_UNKNOWN = 0,   // not polled yet
    KB_HEALTH_ONLINE,
    KB_HEALTH_ERRORS,        // answering, with errors in the last hour
    KB_HEALTH_OFFLINE,       // not responding
} kb_health_state_t;

const char *kb_health_name(kb_health_state_t h); // "unknown", "online", "errors", "offline"

typedef struct {
    kb_health_state_t state;
    int64_t last_ok_ms;          // uptime (ms) of the last successful answer; 0 = never
    int64_t last_try_ms;         // uptime (ms) of the last request
    uint32_t resp_ms;            // duration of the last successful request
    uint16_t errors_today;
    char last_error[KB_ERR_LEN];
    int64_t last_error_ms;       // uptime (ms) of the last error; 0 = none
    bool answered_locally;       // answered over the local network since start
    bool via_cloud;              // the last answer came through a vendor cloud
} kb_health_t;

// A copy of everything known about one unit.
typedef struct {
    char id[KB_ID_LEN];
    char integration[16];
    char brand[KB_BRAND_LEN];
    char name[KB_NAME_LEN];
    kb_kind_t kind;
    char protocol[KB_PROTO_LEN];
    char ip[KB_IP_LEN];
    char mac[KB_MAC_LEN];
    char firmware[KB_FW_LEN];
    char model[KB_MODEL_LEN];
    char maker[KB_BRAND_LEN];    // the manufacturer, which the brand may not name
    char product[KB_PRODUCT_LEN]; // what the maker's app calls it, or ""; for the settings page only
    char serial[KB_SERIAL_LEN];  // as the device or its service gives it, or ""
    char mqtt[33];               // ASCII topic part, fixed when the unit was added
    uint16_t aid;                // HomeKit accessory ID, stable
    uint16_t endpoint;           // Matter endpoint ID, stable
    uint16_t endpoint_outdoor;   // Matter endpoint ID of its outdoor temperature sensor, stable; 0 = none yet
    bool mode_shared;            // another zone sets this one's mode, for the whole system:
    char mode_by[KB_NAME_LEN];   // its name, or "" when nobody knows which it is
    char mode_by_id[KB_ID_LEN];  // and its unit, or "" when it isn't on the bridge
    bool cool_only;              // marked as cooling only (kb_integration_t.offers_cool_only)
    bool supported;              // this firmware has the unit's integration and kind
    char unsupported[12];        // why not, when the firmware knows: "needs_full"; else ""
    bool cloud;                  // reached through a vendor cloud
    bool state_valid;            // at least one successful poll
    kb_state_t state;
    kb_caps_t caps;
    bool caps_known;             // caps from a poll, or kept from an earlier run
    kb_health_t health;
    uint32_t show_on, show_off;  // parts the person turned on or off (KB_SHOW_*)
} kb_unit_info_t;

// What the home apps show about the unit itself: manufacturer, model,
// serial number, and the device's own firmware version ("" when it gives
// none), each as long as Matter allows.
typedef struct {
    char maker[33];
    char model[33];
    bool model_known;            // else `model` is the protocol, standing in for it
    char serial[33];
    char firmware[KB_FW_LEN];
} kb_identity_t;
void kb_unit_identity(const kb_unit_info_t *u, kb_identity_t *out);
// Changes when any of it does, but not with a protocol that stands in for
// the model: a unit reached now on the network, now through a cloud, stays
// the same unit. Never 0.
uint32_t kb_identity_hash(const kb_identity_t *id);

// The parts the platforms show for a unit beside its main service.
static inline uint32_t kb_unit_shows(const kb_unit_info_t *u)
{
    return kb_show_effective(u->kind, &u->caps, u->show_on, u->show_off);
}

// ---- Life cycle (main) -------------------------------------------------

esp_err_t kb_core_init(void);                                   // after kb_settings
esp_err_t kb_core_register(const kb_integration_t *integration); // before kb_core_start
esp_err_t kb_core_start(void);                                  // open units, start their tasks, start accounts
// The station has got an address; called at each change to connected. Units
// make their first request only after the first, one after another rather
// than all at once.
void kb_core_network_up(void);

// ---- Edition -------------------------------------------------------------
// A bridge is full when its memory and flash are enough for every feature,
// and reduced otherwise: Daikin DSIOT adapters only, no accounts, MQTT
// without TLS (docs/architecture.md#full-and-reduced-bridges). Settled in
// kb_core_init, never stored.

typedef enum { KB_EDITION_FULL, KB_EDITION_REDUCED } kb_edition_t;

kb_edition_t kb_core_edition(void);
// Why a bridge is reduced: "flash" or "no_psram"; NULL when it is full.
const char *kb_core_edition_reason(void);
bool kb_core_has_psram(void);
// The most units this bridge serves.
int kb_core_max_units(void);
// An integration this image knows but the edition doesn't run (main, before
// kb_core_start): its units are kept and shown as needing a full bridge.
void kb_core_skip_integration(const char *id);

// Called from the heap's failed-allocation callback, so a request that
// fails at the same time is reported as a memory shortage rather than as
// an unreachable server.
void kb_core_alloc_failed(void);

// ---- Units -------------------------------------------------------------

int kb_core_unit_count(void);
bool kb_core_unit_get(int index, kb_unit_info_t *out);
bool kb_core_unit_find(const char *id, kb_unit_info_t *out);

// Look up by stable platform IDs.
bool kb_core_unit_by_aid(uint16_t aid, kb_unit_info_t *out);
bool kb_core_unit_by_endpoint(uint16_t endpoint, kb_unit_info_t *out);

// Queue a change for a unit. Returns at once; the unit's task merges it
// with others and writes it, a target temperature or humidity once no newer
// value follows (kb_change_due). `done` (may be NULL) runs in the unit task
// with the outcome; it must not block.
typedef void (*kb_done_cb)(const char *unit_id, esp_err_t result, void *ctx);
esp_err_t kb_core_command(const char *id, const kb_change_t *change, kb_done_cb done, void *ctx);

// Poll a unit now ("Poll Now"). The result arrives as an event and a log line.
esp_err_t kb_core_poll_now(const char *id);

// Rename a unit (the name shown in the UI and given to new platform
// accessories). The MQTT topic part does not change.
esp_err_t kb_core_unit_rename(const char *id, const char *name);

// Show a part of a unit in the home apps, or not (KB_SHOW_* bits, each
// either way; the others keep their choice). Stored in the unit document
// as {"show": {"<name>": true|false}}; platforms rebuild the accessory.
esp_err_t kb_core_unit_set_show(const char *id, uint32_t on, uint32_t off);

// Remove a unit: its task stops and its document is deleted. Its platform
// IDs are never handed out again.
esp_err_t kb_core_unit_remove(const char *id);

// Store the Matter endpoint a platform gave the unit (kept for good).
esp_err_t kb_core_unit_set_endpoint(const char *id, uint16_t endpoint);
// The same for the endpoint of its outdoor temperature sensor.
esp_err_t kb_core_unit_set_endpoint_outdoor(const char *id, uint16_t endpoint);

// Mark an air conditioner as cooling only, or not: Heat and Auto leave its
// capabilities at once and stay out after each poll; turning it off brings
// them back with the next poll, which this asks for. ESP_ERR_NOT_SUPPORTED
// when its integration doesn't offer it or it isn't an air conditioner.
esp_err_t kb_core_unit_set_cool_only(const char *id, bool on);
// Whether a unit may be marked so (its integration offers it, and it is an
// air conditioner).
bool kb_core_cool_only_offered(const kb_unit_info_t *u);

// Units the OTA self-test waits for: those that answered over the local
// network. Fills `ids` (comma-separated) and returns how many.
int kb_core_local_units(char *ids, size_t len);

// ---- Events --------------------------------------------------------------

typedef enum {
    KB_EV_STATE = 0,      // a unit's state or caps changed
    KB_EV_HEALTH,         // a unit's health changed (also after every poll)
    KB_EV_UNITS,          // units were added, removed or renamed
    KB_EV_DISCOVERY,      // the candidate list changed, or discovery finished
    KB_EV_ACCOUNT,        // an account was signed in or out, or its session state changed
} kb_event_t;

// Called from kb_core's tasks. Must return quickly and must not call
// kb_core_command() synchronously in a way that waits for the result.
typedef void (*kb_event_cb)(kb_event_t event, const char *unit_id, void *ctx);
esp_err_t kb_core_subscribe(kb_event_cb cb, void *ctx);

// ---- Discovery and adding units ---------------------------------------------

// Start discovery in every integration at once. ESP_ERR_INVALID_STATE
// when one is running already.
esp_err_t kb_core_discover_start(void);
// One integration looks again and its candidates join the list; the others'
// stay. Started by a sign-in. While that integration is still searching, it
// searches once more afterwards.
esp_err_t kb_core_discover_integration(const char *integration);
bool kb_core_discover_running(void);

// Look for a unit of one integration at one address (another subnet, a
// device that doesn't answer broadcasts). Runs in the discovery task; the
// result shows in kb_core_candidates_json()'s "probe" member.
esp_err_t kb_core_probe_start(const char *integration, const char *address);

// The API's /api/units/discovered object: {"running", "candidates": [...],
// "failed": [...], "probe": {...} | null} (http-api.md).
cJSON *kb_core_candidates_json(void);

// Check a credential for a candidate. ESP_ERR_INVALID_ARG = rejected,
// ESP_ERR_NOT_FOUND = no such candidate, ESP_ERR_INVALID_STATE = no TLS
// slot free, KB_ERR_TLS = reached, but without a secure connection, other
// = could not reach it.
esp_err_t kb_core_candidate_credential(const char *id, const char *secret, char *err, size_t err_len);

// Add candidates as units. Already added ones are skipped. *added (may be
// NULL) is how many were added; the result says why any other wasn't, so
// it can be an error with some added: ESP_ERR_NOT_FOUND (no candidate
// ready to add), ESP_ERR_NO_MEM (the unit limit, or no memory for more) or
// ESP_ERR_NOT_ALLOWED (the connection limit).
esp_err_t kb_core_add_units(const char *const *ids, int count, int *added);

// ---- Integrations and accounts -------------------------------------------

int kb_core_integration_count(void);
const kb_integration_t *kb_core_integration_get(int index);
const kb_integration_t *kb_core_integration_find(const char *id);
int kb_core_integration_units(const char *id);   // units of that integration
int kb_core_account_units(const char *id);       // those of them a sign-out removes

typedef enum {
    KB_ACCOUNT_NONE = 0,     // not signed in
    KB_ACCOUNT_CONNECTING,
    KB_ACCOUNT_CONNECTED,
    KB_ACCOUNT_ERROR,
} kb_account_state_t;

const char *kb_account_state_name(kb_account_state_t s);

esp_err_t kb_core_account_sign_in(const char *integration, const char *user, const char *password,
                                  const char *code, const char *region, char *err, size_t err_len);
// Whether `region` is one the integration's account declares (regions);
// true for NULL or "" when it declares none.
bool kb_core_account_region_ok(const char *integration, const char *region);
// ESP_ERR_NOT_ALLOWED: the account would go past the connection limit
// (kb_core_tls_keep_fits); nothing is sent. KB_ACCOUNT_CODE_SENT,
// KB_ACCOUNT_CODE_SMS, KB_ACCOUNT_CODE_APP: the service emailed or texted a
// code, or wants one from the person's authenticator app, to be passed in a
// second call; KB_ACCOUNT_TERMS: it has new terms to accept in its app;
// KB_ACCOUNT_TOO_MANY: it refuses to send more for now.
// KB_ACCOUNT_CODE_EXPIRED: the code is too old. KB_ACCOUNT_LOCKED: the
// service refuses the account for now, whatever the password. KB_ACCOUNT_OTHER:
// another account of this brand is signed in (one per brand); sign it out first.
// Signing out also removes the integration's units, and so takes them out
// of HomeKit, Matter and MQTT; *removed (may be NULL) is how many went.
esp_err_t kb_core_account_sign_out(const char *integration, int *removed);
kb_account_state_t kb_core_account_state(const char *integration, char *user, size_t user_len);

// An account the person signs in to on the service's own page (the
// declaration's `link`). The bridge goes on by itself once they have, whether
// or not the settings page is still open; one such sign-in runs at a time.
typedef enum {
    KB_LINK_NONE = 0,
    KB_LINK_OPENING,         // asking the service for the page's address
    KB_LINK_WAITING,         // for the person to sign in there
    KB_LINK_DONE,
    KB_LINK_FAILED,          // `err` says why
} kb_link_state_t;

typedef struct {
    kb_link_state_t state;
    char *url;               // the page while waiting, else NULL; the caller frees it
    int left_s;              // how long the page is still good for
    esp_err_t err;
} kb_link_info_t;

const char *kb_link_state_name(kb_link_state_t s); // "none", "opening", "waiting", "done", "failed"
// Starts one, or goes on with the one running for that integration, from
// now on for `region`: one declared, or "" (the integration looks for it).
// One that is done counts as running until kb_core_account_link_info has
// said so.
// ESP_ERR_INVALID_STATE: one of another brand runs.
esp_err_t kb_core_account_link_start(const char *integration, const char *region);
void kb_core_account_link_info(const char *integration, kb_link_info_t *out);
void kb_core_account_link_stop(const char *integration);

// For integrations: report the account session's state.
void kb_core_account_set_state(const char *integration, kb_account_state_t state, const char *error);

// ---- Helpers shared by the platform layers ----------------------------------

// The MQTT topic part for a new unit: an ASCII slug of the name, or the
// integration plus the last 6 characters of its local id when the name has
// too little ASCII, or no ASCII but the brand's name (integration or brand).
void kb_core_make_mqtt_slug(const char *integration, const char *brand, const char *local_id, const char *name,
                            char *out, size_t out_len);

#ifdef __cplusplus
}
#endif
