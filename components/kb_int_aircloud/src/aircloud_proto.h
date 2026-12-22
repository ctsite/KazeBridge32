// SPDX-License-Identifier: GPL-3.0-or-later
//
// Messages of the clouds behind Hitachi's airCloud Go app and its Japanese
// counterpart: sign-in and renewal, families, the unit list, what a model
// can do, the translation to and from kb_core's climate kind, and
// commands with their refusals. No ESP-IDF headers, so the host tests build
// it. See docs/aircloud-protocols.md.
//
// What can go wrong is decided here and only carried out by the session:
// what an answer means, which cloud took a sign-in, when a session is over,
// and what to try after a refused command.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#define AG_INTEGRATION_ID "aircloud"
#define AG_BRAND "Hitachi airCloud Go"
#define AG_PROTOCOL_NAME "airCloud"     // shown on the unit detail page
#define AG_USER_AGENT "okhttp/4.9.1"    // the cloud refuses clients that don't look like its app

#define AG_PATH_LOGIN "/iam/auth/sign-in"
#define AG_PATH_REFRESH "/iam/auth/refresh-token"
#define AG_PATH_FAMILIES "/iam/family-account/v2/groups"
#define AG_PATH_UNITS "/rac/ownership/groups/%lld/idu-list"      // family
#define AG_PATH_CLOUD_IDS "/rac/ownership/groups/cloudIds/%lld"  // family
#define AG_PATH_CAPS "/rac/model-wise/rac-configuration"
#define AG_PATH_COMMAND "/rac/basic-idu-control/%s/%lld?familyId=%lld" // one of the two below, unit, family
#define AG_COMMAND_STATUS "general-control-command-status"
#define AG_COMMAND_SHORT "general-control-command"

#define AG_THING_LEN 48                 // the cloud's hardware id, NUL included
#define AG_LOCAL_ID_MAX 38              // KB_ID_LEN - 1 - strlen("aircloud:")
#define AG_NAME_LEN 64
#define AG_CLOUD_ID_LEN 48
#define AG_WORD_LEN 16                  // a mode, fan or swing word
#define AG_WHY_LEN 40                   // a refusal's reason, for the log and the unit page
#define AG_TOKEN_MAX 3500               // a longer one wouldn't fit the request's header buffer

// ---- Clouds ------------------------------------------------------------------

// Two copies of one service. An account exists in one of them only.
typedef enum { AG_CLOUD_GLOBAL = 0, AG_CLOUD_JAPAN, AG_CLOUD_COUNT } ag_cloud_t;

const char *ag_cloud_name(ag_cloud_t c);        // "global", "japan": kept in the account document
int ag_cloud_from_name(const char *name);       // -1 when not known
const char *ag_cloud_base(ag_cloud_t c);        // "https://..."

// ---- Refusals ----------------------------------------------------------------

// The words of an answer that say what went wrong, printable ASCII only.
// The free text ("message") is left out: it may name the account.
typedef struct {
    bool json;                          // the answer was a JSON object
    char state[AG_WHY_LEN];             // errorState
    char trace[AG_WHY_LEN];             // stackTrace: the reason of a refused command
    char type[AG_WHY_LEN];              // type
    char error[AG_WHY_LEN];             // error: the HTTP reason in words
} ag_error_t;

void ag_error_parse(const char *body, ag_error_t *out);
// The most telling of them, "" when there is none.
const char *ag_error_text(const ag_error_t *e);

// A 403 of the check on the client itself (its User-Agent), or of
// something in front of the service: it says nothing about the session.
bool ag_is_gate(int status, const char *body);

// ---- Sign-in -------------------------------------------------------------------

typedef enum {
    AG_USER_EMAIL = 0,
    AG_USER_PHONE,
    AG_USER_NO_COUNTRY,                 // a phone number without its country code
    AG_USER_BAD,                        // neither an email address nor a phone number
} ag_user_t;

// What the person entered, as the cloud wants it: an email address without
// the spaces around it, or a phone number as '+' and digits.
ag_user_t ag_user_read(const char *text, char *out, size_t len);

// The JSON body, or NULL when out of memory. It holds the password: the
// caller wipes it.
char *ag_login_body(ag_user_t kind, const char *user, const char *password);

// What one cloud said to a sign-in.
typedef enum {
    AG_LOGIN_OK = 0,
    AG_LOGIN_UNKNOWN,                   // no such account here, or a wrong password: the cloud doesn't say which
    AG_LOGIN_UNVERIFIED,                // the email address or number isn't confirmed yet
    AG_LOGIN_LOCKED,                    // refused for a while, whatever the password
    AG_LOGIN_LIMITED,                   // too many sign-ins (HTTP 429)
    AG_LOGIN_BLOCKED,                   // the check on the client (HTTP 403)
    AG_LOGIN_UNREACHABLE,               // no usable answer
} ag_login_t;

// `tokens`: the answer held a pair of tokens.
ag_login_t ag_login_class(int status, const char *body, bool tokens);
// The answer to give for the answers of two clouds. The more telling one
// wins, and an account is unknown only when both say so.
ag_login_t ag_login_choose(ag_login_t first, ag_login_t second);

// ---- Tokens --------------------------------------------------------------------

typedef struct {
    char *access, *refresh;             // malloc'd
    int64_t life_s;                     // the access token's, 0 when not known
    int64_t issued;                     // Unix time, 0 when not known
    int64_t refresh_until;              // Unix time, 0 when not known
    int64_t refresh_life_s;             // 0 when not known
} ag_tokens_t;

typedef enum { AG_TOKENS_OK = 0, AG_TOKENS_NONE, AG_TOKENS_TOO_LONG, AG_TOKENS_NO_MEMORY } ag_tokens_res_t;

// The pair in a sign-in or renewal answer. Both must be there. The times
// come from the tokens themselves (JWTs) and from the answer's lifetimes.
ag_tokens_res_t ag_tokens_parse(const char *body, ag_tokens_t *out);
void ag_tokens_free(ag_tokens_t *t);     // wipes them

// Seconds after its issue at which a pair is renewed: half the access
// token's life, so that a bridge switched off for a while still holds a
// young refresh token. 0 when the life isn't known.
int64_t ag_renew_after(const ag_tokens_t *t);
// The same as Unix time, 0 when neither the token nor the clock says when
// it was issued. `now`: Unix time, 0 when the clock isn't set.
int64_t ag_renew_at(const ag_tokens_t *t, int64_t now);
// Whole days until the refresh token ends, -1 when not known.
int ag_refresh_days(const ag_tokens_t *t, int64_t now);

typedef enum {
    AG_RENEW_OK = 0,
    AG_RENEW_OVER,                      // the session has ended: only a new sign-in helps
    AG_RENEW_LATER,                     // keep the tokens and try again later
} ag_renew_t;

ag_renew_t ag_renew_class(int status, const char *body, bool tokens);
// Seconds to wait after the nth failed renewal in a row (from 1).
int ag_renew_wait_s(int nth);

// ---- Request budget ----------------------------------------------------------

#define AG_LIST_EVERY_S 120             // a family's list is read this often

// How often the list may be read, slowed down by HTTP 429.
typedef struct {
    int step;
    int64_t limited_s;                  // when the last 429 came
} ag_pace_t;

int ag_pace_interval(ag_pace_t *p, int64_t now_s);
// A 429 came: the seconds without any list request, and slower from then on.
// `retry_after`: seconds from the header, -1 when absent.
int ag_pace_limited(ag_pace_t *p, int retry_after, int64_t now_s);
int ag_retry_after(const char *header); // -1 when it isn't a number of seconds

// ---- Families and units --------------------------------------------------------

// The family ids, at most `max`; -1 when the answer can't be read.
int ag_families_parse(const char *body, int64_t *out, int max);

typedef enum {
    AG_KIND_RAC = 0,                    // room air conditioner
    AG_KIND_PAC,                        // packaged air conditioner
    AG_KIND_YUTAMPO,                    // hot-water heat pump
    AG_KIND_OTHER,
} ag_kind_t;

typedef struct {
    char thing[AG_THING_LEN];           // vendorThingId, "" when absent
    char local[AG_LOCAL_ID_MAX + 1];    // the unit id's part after "aircloud:"
    int64_t rac_id;                     // the cloud's number for commands, 0 when absent
    int64_t family;
    char name[AG_NAME_LEN];
    ag_kind_t kind;
    int type;                           // racTypeId, -1 when absent
    char cloud_id[AG_CLOUD_ID_LEN];     // the model's key to its capabilities, "" when absent
    bool online;
    bool fault;
    int power;                          // 1, 0, -1 when absent
    char mode[AG_WORD_LEN];             // as reported, so that a command can repeat it
    char fan[AG_WORD_LEN];
    char swing[AG_WORD_LEN];
    float idu;                          // iduTemperature: the target, or the offset in automatic mode
    float rel;                          // relativeTemperature, NAN when absent
    float room;                         // NAN when absent or impossible
    int humidity;                       // the target humidity as reported, -1 when absent
} ag_unit_t;

// The units of a family's list, at most `max`; *total counts what it held.
// -1 when the answer can't be read, a cut one included.
int ag_units_parse(const char *body, int64_t family, ag_unit_t *out, int max, int *total);
// The names of the first unit's fields, for the log: "name,power,mode".
void ag_unit_fields(const char *body, char *out, size_t len);
// The unit id's part after "aircloud:": letters, digits, '-' and '_' in
// lower case; a long id is cut and ends in a hash of the whole.
void ag_local_id(const char *thing, char out[AG_LOCAL_ID_MAX + 1]);
// The model behind a cloud id ("155_RAK-50RPE" -> "RAK-50RPE"), "" when none.
const char *ag_model(const char *cloud_id);

// ---- Capabilities ----------------------------------------------------------------

typedef enum {                          // the first five in kb_mode_t's order
    AG_MODE_UNKNOWN = -1,
    AG_MODE_AUTO = KB_MODE_AUTO,
    AG_MODE_COOL = KB_MODE_COOL,
    AG_MODE_HEAT = KB_MODE_HEAT,
    AG_MODE_DRY = KB_MODE_DRY,
    AG_MODE_FAN = KB_MODE_FAN,
    AG_MODE_DRY_COOL,                   // Japanese units: reported, shown as dry
    AG_MODE_COUNT,
} ag_mode_t;

typedef enum {
    AG_FAN_OTHER = -1,
    AG_FAN_AUTO = 0,
    AG_FAN_LV1,                         // quiet
    AG_FAN_LV2,
    AG_FAN_LV3,
    AG_FAN_LV4,
    AG_FAN_LV5,
    AG_FAN_LV6,
    AG_FAN_LVA,                         // a low automatic step
    AG_FAN_NOWIND,
    AG_FAN_COUNT,
} ag_fan_t;

ag_mode_t ag_mode_of(const char *word);
ag_fan_t ag_fan_of(const char *word);

typedef struct {
    bool present;
    bool temp;                          // a target can be set
    bool fan;                           // the fan speed can be set
    bool swing;
    bool hum;                           // a target humidity can be set
    bool relative;                      // the target is an offset from `ref`
    float min, max;                     // °C, or offsets when relative
    float def;                          // the default target, same scale; NAN when not known
    float ref;
    float step;
    uint16_t fans;                      // bits of ag_fan_t
    ag_fan_t def_fan;
    int def_hum;
} ag_mode_caps_t;

typedef struct {
    bool known;                         // from the cloud, not the defaults
    bool swing_v, swing_h;
    ag_mode_caps_t m[AG_MODE_COUNT];
} ag_caps_t;

// What to assume about a model the cloud says nothing about.
void ag_caps_default(ag_caps_t *caps);
// The request body for one model, or NULL when out of memory.
char *ag_caps_body(const char *cloud_id);
// Read a model's entry. false when it isn't there or says nothing.
bool ag_caps_parse(const char *body, const char *cloud_id, ag_caps_t *caps);
// The cloud id of the model number `type` ("<type>_...") anywhere in an
// answer: 1 found, 0 none, 2 several (don't guess), -1 unreadable.
int ag_cloud_id_find(const char *body, int type, char out[AG_CLOUD_ID_LEN]);

// ---- One unit's memory -------------------------------------------------------------

// What the bridge has seen of a unit and learned from refusals, kept while
// it runs.
typedef struct {
    int last_mode;                      // ag_mode_t
    float target[AG_MODE_COUNT];        // the last target shown per mode, NAN before one was seen
    bool seen_v, seen_h;                // louver axes the unit has reported
    struct {
        bool no_temp, has_temp;         // whether the mode has a target after all
        bool sure;                      // an accepted command said so, not a status
        float max;                      // the highest target taken after a higher one was refused, 0 none
        float step;                     // 1 when only whole degrees were taken, 0 none
        uint16_t bad_fans;              // refused, bits of ag_fan_t
        int hum;                        // the humidity taken after another was refused, -1 none
        uint8_t auto_idu;               // AG_IDU_*
    } learned[AG_MODE_COUNT];
} ag_mem_t;

// iduTemperature beside an offset (general-control-command-status).
#define AG_IDU_AS_READ 0
#define AG_IDU_ZERO 1
#define AG_IDU_ABSOLUTE 2

void ag_mem_init(ag_mem_t *mem);
// Take in a status, with recent commands laid over it.
void ag_mem_see(ag_mem_t *mem, const ag_caps_t *model, const ag_unit_t *u);
// What the unit can do: the model's capabilities and what was learned.
void ag_caps_effective(const ag_caps_t *model, const ag_mem_t *mem, ag_caps_t *out);

// ---- Status --------------------------------------------------------------------------

// Translate into kb_core's climate kind. `caps` are the effective ones.
void ag_unit_to_kb(const ag_unit_t *u, const ag_caps_t *caps, const ag_mem_t *mem, kb_state_t *state,
                   kb_caps_t *out);

// ---- Commands --------------------------------------------------------------------

// A command is the unit's whole state.
typedef struct {
    bool power;
    ag_mode_t mode;
    char mode_word[AG_WORD_LEN];
    char fan[AG_WORD_LEN];
    char swing[AG_WORD_LEN];
    float idu;                          // iduTemperature
    float rel;                          // relativeTemperature
    float short_idu;                    // iduTemperature on the short path, where an offset goes into it
    int hum;
    bool asked_temp;                    // the person named the target
    bool offset;                        // automatic mode with an offset for a target
} ag_cmd_t;

typedef enum {
    AG_BUILD_OK = 0,
    AG_BUILD_NOTHING,                   // nothing this unit has
    AG_BUILD_NO_MODE,                   // the unit doesn't have the mode asked for
} ag_build_t;

// The command for a change: what the person changed, the rest as the unit
// reported it, everything fitted to what the mode takes. A target for a
// mode the unit isn't in is only remembered.
ag_build_t ag_cmd_build(const ag_unit_t *u, const ag_caps_t *caps, ag_mem_t *mem, const kb_change_t *chg,
                        ag_cmd_t *out);

// The body for one of the two paths, or NULL when out of memory.
char *ag_cmd_body(const ag_cmd_t *c, bool short_path);

// The part of a command a refusal names.
typedef enum { AG_FIELD_NONE = 0, AG_FIELD_TEMP, AG_FIELD_FAN, AG_FIELD_SWING, AG_FIELD_HUM, AG_FIELD_MODE } ag_field_t;

typedef enum {
    AG_ANSWER_DONE = 0,
    AG_ANSWER_RUNNING,                  // the unit still carries out the command before: again in a moment
    AG_ANSWER_LIMITED,                  // the account's request limit
    AG_ANSWER_REFUSED,                  // *field and `why` say what for
    AG_ANSWER_NO_REASON,                // refused without a reason: perhaps the other path takes it
    AG_ANSWER_FAILED,
} ag_answer_t;

ag_answer_t ag_cmd_answer(int status, const char *body, ag_field_t *field, char why[AG_WHY_LEN]);

// What was tried so far for one command.
typedef struct {
    float temps[5];                     // refused targets
    int n_temps;
    uint16_t fans;                      // refused, bits of ag_fan_t
    bool hum, swing, mode;              // changed once already
    bool other_path;
    int sent;                           // requests made
} ag_try_t;

#define AG_SENDS_MAX 8                  // requests for one command at most

// Change the refused part to the next value worth a try. false when there is
// none. Power never changes, and the mode only from dry-cool to dry.
bool ag_cmd_repair(ag_cmd_t *c, const ag_caps_t *caps, ag_try_t *t, ag_field_t field, bool short_path);
// The command was taken: remember what it took to get there.
void ag_cmd_learn(ag_mem_t *mem, const ag_cmd_t *c, const ag_try_t *t, bool short_path);
// The unit as the command leaves it.
void ag_cmd_to_unit(const ag_cmd_t *c, ag_unit_t *u);

// The cloud's list shows the old values for a while after a command. Each
// part a command changed keeps its new value until a list read later agrees.
typedef struct {
    uint32_t mask;                      // KB_CHG_* still waited for
    ag_cmd_t sent;
} ag_overlay_t;

// `before`: the unit the command was built on. `asked`: what the person
// changed (KB_CHG_*), which counts even where the last list already showed
// it, since that may have been out of date.
void ag_overlay_add(ag_overlay_t *o, const ag_unit_t *before, const ag_cmd_t *sent, uint32_t asked);
// `newer`: `u` was read after the command.
void ag_overlay_lay(ag_overlay_t *o, ag_unit_t *u, bool newer);
