// SPDX-License-Identifier: GPL-3.0-or-later
//
// The interface every integration (kb_int_*) implements. An integration is
// one protocol family together with its discovery. It depends only on
// kb_core and ESP-IDF; only main/ knows which integrations exist and
// registers them with kb_core_register().
//
// kb_core owns scheduling: it creates one task per unit, keeps the minimum
// gap between requests to one unit, merges commands that arrive while a
// request runs, and tracks health. The integration only speaks its protocol.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kb_unit kb_unit_t;

// What a candidate needs before it can be added.
typedef enum {
    KB_CRED_NONE = 0,
    KB_CRED_DIGITS,     // exactly `length` digits (Daikin BRP072C key: 13)
    KB_CRED_PASSWORD,   // free text up to `length` bytes (SkyFi password)
    KB_CRED_ACCOUNT,    // the integration's account brings it: the page offers that sign-in
} kb_cred_type_t;

typedef struct {
    kb_cred_type_t type;
    uint8_t length;
} kb_cred_decl_t;

typedef enum {
    KB_CAND_READY = 0,
    KB_CAND_NEEDS_CREDENTIAL,
    KB_CAND_UNSUPPORTED,
} kb_cand_status_t;

#define KB_ID_LEN 48
// An integration's id is stored as "a_<id>" and "t_<id>", and an NVS key
// takes 15 characters. A brand is shown whole up to 32 characters, the
// most Matter's VendorName takes. kb_core_register refuses longer ones.
#define KB_INTEG_ID_MAX 12
#define KB_BRAND_LEN 33
#define KB_NAME_LEN 64
#define KB_PROTO_LEN 16
#define KB_IP_LEN 40
#define KB_MAC_LEN 18
#define KB_MODEL_LEN 32
#define KB_FW_LEN 24
#define KB_PRODUCT_LEN 32
#define KB_SERIAL_LEN 33
#define KB_ERR_LEN 64

// A unit found by discovery, not added yet.
typedef struct {
    char id[KB_ID_LEN];           // "<integration>:<id>", e.g. "daikin:001122aabbcc"; never changes
    char name[KB_NAME_LEN];       // UTF-8, as set in the vendor's app
    char protocol[KB_PROTO_LEN];  // shown to people, e.g. "DSIOT"
    char ip[KB_IP_LEN];           // empty for cloud-only units
    char mac[KB_MAC_LEN];         // "00:11:22:aa:bb:cc" or empty
    char product[KB_PRODUCT_LEN]; // what the maker's app calls it ("Purifier Cool"), or ""
    char maker[KB_BRAND_LEN];     // the manufacturer, where the integration has several, or ""
    char model[KB_MODEL_LEN];
    char firmware[KB_FW_LEN];
    kb_kind_t kind;
    kb_cand_status_t status;
    kb_cred_decl_t credential;    // type NONE unless status is NEEDS_CREDENTIAL
    bool credential_ok;           // a credential was verified for it
    bool cloud;                   // reached through a vendor cloud
    char reason[24];              // why it is unsupported: "cloud_only", or ""
    bool asked;                   // found at an address a person entered; set by kb_core
    cJSON *cfg;                   // the integration's own object for the unit document; kb_core owns it after report
} kb_candidate_t;

// Called by an integration's discover() for each unit it finds. kb_core
// copies the candidate and takes ownership of `cfg`; the integration must
// not touch `cfg` afterwards. Reporting the same id again replaces the
// earlier entry (a later reply can carry more detail).
typedef void (*kb_found_cb)(kb_candidate_t *candidate, void *ctx);

// An account that belongs to the whole integration (a cloud login), as
// opposed to a credential that belongs to one unit (an adapter key).
typedef struct {
    const char *user_label;       // "email", "phone" or "email_phone" (either); the UI translates it
    uint8_t password_max;
    // Stack of the task that runs account_sign_in; 0 = 10240, room for a
    // TLS handshake. Less when the integration does TLS in a task of its own.
    uint32_t sign_in_stack;
    // A signed-in account keeps a TLS connection open (a cloud session),
    // so it counts against the connection limit (kb_core_tls_keep_fits).
    bool keeps_tls;
    // Sign-in takes a code the service sends (by email) after the user name
    // and password: account_sign_in is called first without a code, sends
    // for one and returns KB_ACCOUNT_CODE_SENT; the page then calls again
    // with the code. Declared only when every sign-in takes one: the page
    // then says so on its first button.
    bool code_step;
    // After sign-in the account runs on what the service handed out
    // (Dyson: the units' own keys), so the password is never kept and the
    // page says so. Every other account keeps it, because its session
    // expires and the bridge must sign in again by itself.
    bool token_only;
    // Every unit of the account is reached through the service's cloud,
    // never on the local network; the page says so at sign-in.
    bool cloud_only;
    // The countries or regions the service asks for at sign-in, as ISO
    // 3166-1 alpha-2 codes separated by commas ("AU,AT,TW"), or NULL when
    // it asks for none. The page offers them in a list, named in its own
    // language; the chosen one reaches account_sign_in as "region" in
    // `doc`, and stays in the account document.
    const char *regions;
    // The person signs in on the service's own page, which the settings page
    // opens, and the bridge never sees the password: account_link runs
    // instead of account_sign_in. With `regions` the region is then a
    // choice of its own: none means that the integration looks for the one
    // that has the account's devices (kb_core_account_found_region), and the
    // person may change it at any time.
    bool link;
} kb_account_decl_t;

// account_sign_in answers: the code is on its way (code_step), or the
// service refuses to send more codes for now. kb_core_account_sign_in adds
// one: another account of the brand is signed in. In a range of this
// project's own, so that no error an integration passes on reads as one.
#define KB_ERR_BASE 0x4B000
#define KB_ACCOUNT_CODE_SENT (KB_ERR_BASE + 1)
#define KB_ACCOUNT_TOO_MANY (KB_ERR_BASE + 2)
#define KB_ACCOUNT_OTHER (KB_ERR_BASE + 3)
// The code entered belongs to no sign-in still open: it is too old, or the
// bridge restarted since. Only a new one helps, not another password.
#define KB_ACCOUNT_CODE_EXPIRED (KB_ERR_BASE + 4)
// The device was reached and speaks TLS, but no secure connection could be
// agreed on (kb_core_tls_error). From verify_credential and probe the
// person is told that, not that nothing answered.
#define KB_ERR_TLS (KB_ERR_BASE + 5)
// The service refuses this account's sign-in for now, whatever the
// password: too many failed tries, and another one can prolong it. Not
// ESP_ERR_INVALID_ARG, which says that the password is wrong.
#define KB_ACCOUNT_LOCKED (KB_ERR_BASE + 6)
// As KB_ACCOUNT_CODE_SENT, but the code isn't in an email: the person's
// authenticator app shows it, or the service texted it. An account may
// answer any of the three without declaring code_step, when only some of
// its accounts are asked for a code.
#define KB_ACCOUNT_CODE_APP (KB_ERR_BASE + 7)
#define KB_ACCOUNT_CODE_SMS (KB_ERR_BASE + 8)
// The login is right, but the service wants its new terms accepted first,
// which is the person's to do in the vendor's app.
#define KB_ACCOUNT_TERMS (KB_ERR_BASE + 9)
// Whether an answer of account_sign_in asks for a code.
#define kb_account_wants_code(err) \
    ((err) == KB_ACCOUNT_CODE_SENT || (err) == KB_ACCOUNT_CODE_APP || (err) == KB_ACCOUNT_CODE_SMS)

#define KB_POLL_SKIPPED ESP_ERR_NOT_FINISHED

typedef struct kb_integration {
    const char *id;               // "daikin": the prefix of its unit IDs, at most KB_INTEG_ID_MAX ASCII characters
    const char *brand;            // "Daikin": shown in the UI, never translated, shorter than KB_BRAND_LEN
    // Who makes the devices, for the home apps' manufacturer field, when the
    // brand names an app or a service rather than the maker ("Panasonic"
    // for Panasonic Comfort Cloud). NULL: the brand.
    const char *maker;
    uint32_t unit_stack;          // stack size in bytes of each unit task; TLS needs more
    // Optional: the stack a unit needs, from its stored integration object
    // (for example more for a TLS adapter). NULL or 0 = unit_stack.
    uint32_t (*unit_stack_for)(const cJSON *cfg);
    // Whether a reduced bridge runs this stored unit
    // (docs/architecture.md#full-and-reduced-bridges). NULL: every unit.
    bool (*runs_reduced)(const cJSON *cfg);
    // Whether a stored unit lives on the account, and so goes when it is
    // signed out. NULL: every unit of the integration. An integration that
    // also reaches units without the account keeps those.
    bool (*needs_account)(const cJSON *cfg);
    // The person may mark an air conditioner as cooling only, for adapters
    // that report heating and Auto on units that only cool (Daikin): those
    // modes then leave the unit's capabilities everywhere.
    bool offers_cool_only;
    // It speaks a standard that other integrations' devices may answer too.
    // A device one of those can control already is listed there alone,
    // unless a person enters its address here
    // (docs/architecture.md#one-device-two-integrations).
    bool yields;
    // What it gives as the model may be something else, such as a code of
    // the single device: nobody has compared it with a real unit yet. Usage
    // statistics then leave it out (docs/usage-statistics.md#models).
    bool model_unsure;
    uint32_t min_gap_ms;          // default minimum gap between two requests to one unit
    uint32_t poll_ms;             // default interval between status polls
    const kb_account_decl_t *account; // NULL when the integration has no account

    // Scan the local network (and, once signed in, the account) for units,
    // reporting each through `found`. Blocking; runs in a kb_core task, at
    // the same time as the other integrations' discover(). Must return
    // within about `timeout_ms`, closing every socket it opened. NULL when
    // the integration has nothing to discover.
    esp_err_t (*discover)(uint32_t timeout_ms, kb_found_cb found, void *ctx);

    // Look at one address that discovery can't reach (another subnet, a
    // device that doesn't answer broadcasts) and report what answers there
    // through `found`. `address` is an IP or host name, optionally with
    // ":port". Blocking, bounded like discover(). NULL when the integration
    // can't add a unit by address. Return ESP_ERR_NOT_FOUND when nothing of
    // this integration answered.
    esp_err_t (*probe)(const char *address, uint32_t timeout_ms, kb_found_cb found, void *ctx);

    // Check a credential for a candidate (register a key with the adapter,
    // try a password). On success, store whatever the unit needs later in
    // candidate->cfg and return ESP_OK. Return ESP_ERR_INVALID_ARG when the
    // device rejected it (the UI shows "rejected"), another error when the
    // device could not be reached. `err` receives a short English reason
    // for the log, e.g. "HTTP 403".
    esp_err_t (*verify_credential)(kb_candidate_t *candidate, const char *secret, char *err, size_t err_len);

    // Prepare a unit. `cfg` is the integration's own copy of its object in
    // the unit document; it may change it from the unit's task without any
    // lock, and kb_unit_save_cfg() copies it back and stores it.
    // `*drv` receives the integration's per-unit state. Runs in the unit
    // task before the first poll, and again after a close().
    esp_err_t (*open)(kb_unit_t *unit, cJSON *cfg, void **drv);

    // Read the unit. Fill `state` and `caps` completely (start from the
    // values passed in, which are the last known ones). Return ESP_OK on
    // success; otherwise set the reason with kb_unit_set_error().
    // KB_POLL_SKIPPED means the poll was not made for a reason outside the
    // unit (a shared cloud busy), or failed without being an error yet (one
    // lost request): health and state stay as they were.
    esp_err_t (*poll)(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps);

    // Apply a change. `current` is the last known state. Return ESP_OK
    // once the unit accepted it; kb_core then applies the change to its
    // copy of the state and polls again soon after.
    esp_err_t (*apply)(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change);

    // Free the per-unit state. The unit is being removed or reopened.
    void (*close)(kb_unit_t *unit, void *drv);

    // Account (optional, only with `account` set). sign_in checks the
    // login and fills `doc` with what must be kept (it becomes the
    // account document; the password is kept in it too, so sign-in can be
    // repeated, unless the account is token_only). Return
    // ESP_ERR_INVALID_ARG when the service rejected the login (or the
    // code). `code` is NULL, or the code the service sent (code_step).
    // With `regions` declared, `doc` arrives holding the chosen "region".
    // start/stop run the account session around a sign-in.
    esp_err_t (*account_sign_in)(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                 size_t err_len);
    // With `link` declared: get the address of the service's sign-in page,
    // hand it over with kb_core_account_link_page, and wait until the person
    // has signed in there or kb_core_account_link_stopped says to give up.
    // Then `doc` gets "user" and "tokens", an object that kb_core stores as
    // kb_core_account_tokens_save does, once nobody can leave any more. Return
    // KB_ACCOUNT_OTHER, with nothing stored, when it is another account than
    // the one signed in (kb_core_account_is_other), and
    // KB_ACCOUNT_CODE_EXPIRED when nobody signed in in time. Runs in a task
    // of its own, with sign_in_stack.
    esp_err_t (*account_link)(cJSON *doc, char *err, size_t err_len);
    esp_err_t (*account_start)(cJSON *doc);
    void (*account_stop)(void);
} kb_integration_t;

// ---- Calls an integration makes on its units --------------------------

const char *kb_unit_id(const kb_unit_t *unit);      // "daikin:001122aabbcc"
const char *kb_unit_local_id(const kb_unit_t *unit); // "001122aabbcc"

// Connection details shown on the unit detail page. NULL leaves a field as is.
void kb_unit_set_info(kb_unit_t *unit, const char *ip, const char *mac, const char *protocol,
                      const char *firmware, const char *model);

// What the device says it is: its maker, where devices of one integration
// have several, and its serial number, for the home apps (kb_identity.h);
// and the product as the maker's app calls it, for the settings page. Kept
// in the unit document, so the accessory has them from the next start on.
// NULL leaves a field as is.
void kb_unit_set_identity(kb_unit_t *unit, const char *maker, const char *product, const char *serial);

// A zone whose mode another zone sets for the whole system: that one's name,
// "" when nobody knows which it is, or NULL when the unit's mode is its own.
// The settings page then offers no modes for the unit, and leads to the other
// when the unit with `local_id` of the same integration is on the bridge,
// whose name there goes first.
void kb_unit_set_mode_by(kb_unit_t *unit, const char *local_id, const char *name);

// From `apply`, before it returns ESP_OK: the fields (KB_CHG_*) of the change
// that were not sent, or don't count yet, so that nobody is shown them as
// done.
void kb_unit_left_out(kb_unit_t *unit, uint32_t fields);

// Why the request being made fails, English, e.g. "HTTP 429, retried after 2 s".
// It becomes the unit's last error when the request returns a failure.
void kb_unit_set_error(kb_unit_t *unit, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Override the integration's default gap or poll interval for this unit.
void kb_unit_set_gap(kb_unit_t *unit, uint32_t min_gap_ms);
void kb_unit_set_poll_interval(kb_unit_t *unit, uint32_t poll_ms);

// Mark whether the last answer came through a vendor cloud (true) or the
// local network (false). The OTA self-test waits only for units that answered
// locally before the update.
void kb_unit_set_via_cloud(kb_unit_t *unit, bool via_cloud);

// Save the unit's integration object (as changed by the integration) to
// the unit document. Unknown keys in it are kept.
esp_err_t kb_unit_save_cfg(kb_unit_t *unit);

// Find a unit of this integration by its local id, for pushed state.
// Valid until the unit is removed; call from the integration's own tasks.
kb_unit_t *kb_unit_find(const char *integration, const char *local_id);

// The unit's energy meter as it reads now, Wh, from poll(). It may start
// again from zero (it rolls over, or counts per run or per month): kb_core
// keeps state.energy_wh, the total that only grows, and the unit document
// keeps what it needs across restarts. Set caps.energy with it.
void kb_unit_set_energy(kb_unit_t *unit, double meter_wh);

// Ask kb_core to poll the unit soon (for example after a push hinted at a change).
void kb_unit_request_poll(kb_unit_t *unit);
// The person marked the unit as cooling only (offers_cool_only). kb_core
// takes Heat and Auto out of the capabilities after each poll; an
// integration that derives more from the modes (setpoint limits, swing)
// leaves them out itself.
bool kb_unit_cool_only(const kb_unit_t *unit);
// This unit can't run on this bridge, for a reason the UI explains
// ("needs_full": a reduced bridge doesn't run its protocol). kb_core stops
// polling it and keeps it, as it keeps units of unknown integrations.
void kb_unit_set_unsupported(kb_unit_t *unit, const char *reason);

// ---- Bridge-wide services for integrations ----------------------------

// TLS sessions are expensive on an ESP32: every TLS request of an
// integration, and a cloud integration's permanent session, holds one of a
// bridge-wide number of slots. Returns false when no slot freed up in time.
bool kb_core_tls_acquire(uint32_t timeout_ms);
void kb_core_tls_release(void);
// How often the station has got onto its network since the start. A wait
// after failures ends early when it changes (kb_retry.h).
uint32_t kb_core_network_ups(void);
// What a failed TLS handshake means, from mbedTLS's error (either sign):
// KB_ERR_TLS when the other side speaks TLS but no secure connection could
// be agreed on, ESP_ERR_NO_MEM, or ESP_FAIL when nothing there spoke TLS.
// `err` names it, with the code, for the unit page and the log.
esp_err_t kb_core_tls_error(int mbedtls_error, char *err, size_t err_len);

// The connection limit. A connection that stays open (a signed-in account
// whose decl keeps_tls, or MQTT over TLS) keeps one of those slots, and
// all slots but one may be kept, so requests always have one
// (docs/architecture.md#flash-and-memory). Services other than accounts
// say whether they keep one; who is an integration id or a service name
// ("mqtt"). Fits says whether who may keep one, counting everyone else.
void kb_core_tls_keeper(const char *who, bool keeps);
bool kb_core_tls_keep_fits(const char *who);

// The bridge's base MAC as 12 lowercase hex digits; for deterministic
// identifiers such as the BRP072C terminal UUID.
const char *kb_core_bridge_mac_hex(void);

// Whether the wall clock is set (SNTP), and Unix time in seconds. Signed
// cloud requests need it.
bool kb_core_clock_synced(void);

// Account access tokens: kept in their own settings document ("t_<id>"),
// which the settings backup leaves out, because signing in again gets new
// ones. load returns a copy the caller frees, or NULL when none is stored.
cJSON *kb_core_account_tokens_load(const char *integration);
esp_err_t kb_core_account_tokens_save(const char *integration, const cJSON *tokens);

// The stored account document (user, password and what sign_in kept), a
// copy the caller frees, or NULL when not signed in.
cJSON *kb_core_account_doc(const char *integration);
// Whether an account other than `user` is signed in: a brand has one at a
// time.
bool kb_core_account_is_other(const char *integration, const char *user);
// The region whose devices the account lists: one of those declared, or ""
// for none chosen. Kept in the account document.
esp_err_t kb_core_account_set_region(const char *integration, const char *region);
// The same from the integration, which looked for the region itself: nothing
// when the person has chosen one meanwhile.
esp_err_t kb_core_account_found_region(const char *integration, const char *region);

// For account_link: the page to sign in on and how long it is good for, and
// whether the person has left.
void kb_core_account_link_page(const char *integration, const char *url, int valid_s);
bool kb_core_account_link_stopped(const char *integration);

#ifdef __cplusplus
}
#endif
