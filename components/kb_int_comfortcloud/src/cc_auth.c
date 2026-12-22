// SPDX-License-Identifier: GPL-3.0-or-later

#include "cc_auth.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"

#define TENANT "pdpauthglb-a1"
#define CONNECTION "PanasonicID-Authentication"
#define SCOPE "openid offline_access comfortcloud.control a2w.control"
#define AUDIENCE "https://digital.panasonic.com/" CC_CLIENT_ID "/api/v1/"
#define GRANT_MFA "http://auth0.com/oauth/grant-type/mfa-otp"

#define URL_CAP 2048
#define MAX_HOPS 8       // redirects in one sign-in
#define MAX_LOOKS 5      // at a code the service is still checking
#define LOOK_EVERY_MS 2000
#define SECRET_CAP 4096  // the longest token taken from a page

enum {
    ST_AUTHORIZE,  // the authorize address
    ST_PAGE,       // the sign-in page, for its cookies
    ST_PASSWORD,
    ST_CALLBACK,   // the page's own form
    ST_RESUME,     // redirects back to the app
    ST_TOKEN,
    ST_CLASSIC,    // the classic second factor's code
    ST_START,      // Guardian: open the transaction
    ST_TEXT,       // have the code texted
    ST_VERIFY,     // the code
    ST_LOOK,       // was it accepted?
    ST_ACCEPTED,   // back to the page with the signature
};

static void wipe_free(char **s)
{
    if (*s) {
        memset(*s, 0, strlen(*s));
        free(*s);
        *s = NULL;
    }
}

static void request_clear(cc_request_t *r)
{
    free(r->url);
    wipe_free(&r->body);
    wipe_free(&r->bearer);
    memset(r, 0, sizeof(*r));
}

// ---- Addresses ----------------------------------------------------------------------

static bool under(const char *host, const char *domain)
{
    size_t h = strlen(host), d = strlen(domain);
    return h >= d && !strcmp(host + h - d, domain) && (h == d || host[h - d - 1] == '.');
}

bool cc_url_trusted(const char *url)
{
    if (!url || strlen(url) >= URL_CAP) {
        return false;
    }
    for (const char *p = url; *p; p++) {
        if (*p <= 0x20 || *p >= 0x7f || *p == '\\') {
            return false;
        }
    }
    char mine[128], theirs[128];
    if (!kb_wa_url_origin(url, theirs, sizeof(theirs)) || !kb_wa_url_origin(CC_AUTH_BASE, mine, sizeof(mine))) {
        return false;
    }
    if (!strcasecmp(mine, theirs)) {
        return true;
    }
    char host[128];
    if (strncasecmp(url, "https://", 8) || !kb_wa_url_host(url, host, sizeof(host))) {
        return false;
    }
    for (const char *p = host; *p; p++) { // no port, no user name
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '.') {
            return false;
        }
    }
    return under(host, "panasonic.com") || under(host, "auth0.com");
}

// ---- What a page hands on -------------------------------------------------------------

static bool same_word(const char *p, const char *end, const char *word)
{
    size_t n = strlen(word);
    return (size_t)(end - p) == n && !strncasecmp(p, word, n);
}

// One attribute of a tag: moves *p past it and gives its name and value.
// False at the tag's end.
static bool next_attr(const char **p, const char **name, const char **name_end, const char **val, const char **val_end)
{
    const char *s = *p;
    while (*s && (isspace((unsigned char)*s) || *s == '/')) {
        s++;
    }
    if (!*s || *s == '>') {
        *p = s;
        return false;
    }
    *name = s;
    while (*s && !isspace((unsigned char)*s) && *s != '=' && *s != '>' && *s != '/') {
        s++;
    }
    if (s == *name) {
        s++; // a stray '='
    }
    *name_end = s;
    *val = *val_end = s;
    const char *q = s;
    while (isspace((unsigned char)*q)) {
        q++;
    }
    if (*q == '=') {
        q++;
        while (isspace((unsigned char)*q)) {
            q++;
        }
        if (*q == '"' || *q == '\'') {
            char quote = *q++;
            *val = q;
            while (*q && *q != quote) {
                q++;
            }
            *val_end = q;
            s = *q ? q + 1 : q;
        } else {
            *val = q;
            while (*q && !isspace((unsigned char)*q) && *q != '>') {
                q++;
            }
            *val_end = s = q;
        }
    }
    *p = s;
    return true;
}

static char *dup_range(const char *a, const char *b)
{
    char *s = malloc((size_t)(b - a) + 1);
    if (s) {
        memcpy(s, a, (size_t)(b - a));
        s[b - a] = '\0';
    }
    return s;
}

// Step through the page's hidden inputs; *name and *value are malloc'd.
// 1 for an input, 0 at the end, -1 when out of memory.
static int next_hidden(const char **p, char **name, char **value)
{
    const char *s = *p;
    while (*s) {
        if (strncasecmp(s, "<input", 6) || !(isspace((unsigned char)s[6]) || s[6] == '/')) {
            s++;
            continue;
        }
        s += 6;
        const char *n, *ne, *v, *ve, *nm = NULL, *nme = NULL, *vl = NULL, *vle = NULL;
        bool hidden = false;
        while (next_attr(&s, &n, &ne, &v, &ve)) {
            if (same_word(n, ne, "type")) {
                hidden = same_word(v, ve, "hidden");
            } else if (same_word(n, ne, "name") && !nm) {
                nm = v;
                nme = ve;
            } else if (same_word(n, ne, "value") && !vl) {
                vl = v;
                vle = ve;
            }
        }
        if (hidden && nm && nme > nm) {
            *p = s;
            *name = dup_range(nm, nme);
            *value = vl ? dup_range(vl, vle) : calloc(1, 1);
            if (!*name || !*value) {
                free(*name);
                wipe_free(value);
                return -1;
            }
            kb_wa_html_unescape(*name);
            kb_wa_html_unescape(*value);
            return 1;
        }
    }
    *p = s;
    return 0;
}

char *cc_hidden_form(const char *html)
{
    const char *p = html;
    char *name, *value;
    size_t cap = 1;
    int r;
    // Encoding makes a character three at most.
    while ((r = next_hidden(&p, &name, &value)) > 0) {
        cap += 3 * (strlen(name) + strlen(value)) + 3;
        free(name);
        wipe_free(&value);
    }
    char *form = r == 0 ? calloc(1, cap) : NULL;
    p = html;
    while (form && (r = next_hidden(&p, &name, &value)) > 0) {
        bool ok = kb_wa_form_add(form, cap, name, value);
        free(name);
        wipe_free(&value);
        if (!ok) {
            wipe_free(&form);
        }
    }
    return form;
}

// Past a string literal that opens at `s`; the text goes to `out` when
// given. NULL when it doesn't end or is too long.
static const char *js_string(const char *s, char *out, size_t cap)
{
    char quote = *s++;
    size_t n = 0;
    while (*s && *s != quote) {
        unsigned c = (unsigned char)*s++;
        if (c == '\\') {
            int digits = *s == 'u' ? 4 : *s == 'x' ? 2 : 0;
            if (digits) {
                char hex[5] = "";
                for (int i = 0; i < digits && isxdigit((unsigned char)s[1 + i]); i++) {
                    hex[i] = s[1 + i];
                }
                if (strlen(hex) != (size_t)digits) {
                    return NULL;
                }
                c = (unsigned)strtoul(hex, NULL, 16);
                s += 1 + digits;
            } else if (*s) {
                c = (unsigned char)*s++;
                c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
            } else {
                return NULL;
            }
        }
        if (out) {
            if (n + 1 >= cap || !c || c > 0xff) {
                return NULL;
            }
            out[n++] = (char)c;
        }
    }
    if (!*s) {
        return NULL;
    }
    if (out) {
        out[n] = '\0';
    }
    return s + 1;
}

// The string member `name` of the object literal that opens at `s`.
static char *literal_member(const char *s, const char *name)
{
    char key[48] = "";
    bool value = false; // a ':' followed the key
    int depth = 0;
    while (s && *s) {
        if (s[0] == '/' && s[1] == '/') {
            s += strcspn(s, "\r\n");
        } else if (s[0] == '/' && s[1] == '*') {
            const char *e = strstr(s + 2, "*/");
            s = e ? e + 2 : NULL;
        } else if (*s == '"' || *s == '\'') {
            if (value && !strcmp(key, name)) {
                char *out = malloc(SECRET_CAP);
                if (out && !js_string(s, out, SECRET_CAP)) {
                    out[0] = '\0';
                }
                if (out && !out[0]) {
                    free(out);
                    out = NULL;
                }
                return out;
            }
            char k[sizeof(key)] = "";
            if (!value && !js_string(s, k, sizeof(k))) { // a key may be written as a string
                k[0] = '\0';
            }
            strcpy(key, k);
            value = false;
            s = js_string(s, NULL, 0);
        } else if (isalpha((unsigned char)*s) || *s == '_' || *s == '$') {
            const char *e = s;
            while (isalnum((unsigned char)*e) || *e == '_' || *e == '$') {
                e++;
            }
            size_t n = (size_t)(e - s);
            n = value || n >= sizeof(key) ? 0 : n; // a value, or no key of ours
            memcpy(key, s, n);
            key[n] = '\0';
            value = false;
            s = e;
        } else {
            if (*s == ':') {
                value = true;
            } else if (*s == '{') {
                depth++;
            } else if (*s == '}' && --depth <= 0) {
                return NULL;
            }
            if (*s != ':' && strchr("{},", *s)) {
                value = false;
                key[0] = '\0';
            }
            s++;
        }
    }
    return NULL;
}

char *cc_page_setting(const char *html, const char *name)
{
    static const char CONFIG[] = "__g_config";
    char *found = NULL;
    // The page's scripts may name it more than once.
    for (const char *p = html; !found && p && (p = strstr(p, CONFIG)) != NULL; p += sizeof(CONFIG) - 1) {
        found = literal_member(strchr(p, '{'), name);
    }
    return found;
}

// ---- The machine ------------------------------------------------------------------------

static void set_detail(cc_flow_t *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(f->detail, sizeof(f->detail), fmt, ap);
    va_end(ap);
}

static void fail(cc_flow_t *f, cc_fail_t why)
{
    request_clear(&f->req);
    f->state = CC_FLOW_FAILED;
    f->fail = why;
}

static void out_of_memory(cc_flow_t *f)
{
    set_detail(f, "out of memory");
    fail(f, CC_FAIL_MEMORY);
}

// Ask the person for the code, again when `why` says so.
static void want_code(cc_flow_t *f, cc_fail_t why)
{
    request_clear(&f->req);
    f->state = CC_FLOW_CODE;
    f->fail = why;
}

// The next request; takes over `url`, `body` and `bearer`.
static void next_request(cc_flow_t *f, int step, const char *what, bool post, char *url, char *body,
                         char *bearer)
{
    request_clear(&f->req);
    f->req = (cc_request_t){.post = post, .url = url, .body = body, .bearer = bearer, .what = what};
    // The app's own requests, as against the ones its pages make.
    f->req.browser = step != ST_AUTHORIZE && step != ST_PASSWORD && step != ST_TOKEN && step != ST_CLASSIC;
    f->step = step;
    f->state = CC_FLOW_SEND;
    f->fail = CC_FAIL_NONE;
    if (!url) {
        out_of_memory(f);
    } else if (!cc_url_trusted(url)) {
        set_detail(f, "the %s goes to a host that isn't the service's", what);
        fail(f, CC_FAIL_SERVICE);
    }
}

static char *print_delete(cJSON *o)
{
    char *s = o ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    return s;
}

// A JSON object from names and values, ending in NULL.
static char *json_of(const char *name, ...)
{
    cJSON *o = cJSON_CreateObject();
    va_list ap;
    va_start(ap, name);
    for (const char *n = name; o && n; n = va_arg(ap, const char *)) {
        const char *v = va_arg(ap, const char *);
        if (!cJSON_AddStringToObject(o, n, v ? v : "")) {
            cJSON_Delete(o);
            o = NULL;
        }
    }
    va_end(ap);
    return print_delete(o);
}

// A word a service uses for an error, made safe for the log.
static void word_of(const cJSON *root, const char *key, char *out, size_t cap)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, key));
    size_t n = 0;
    for (; s && *s && n + 1 < cap; s++) {
        if (!isalnum((unsigned char)*s) && *s != '_' && *s != '-' && *s != '.') {
            break;
        }
        out[n++] = *s;
    }
    out[n] = '\0';
}

// True, and the sign-in ended, when the service is in trouble or holds
// this client off.
static bool trouble(cc_flow_t *f, int status)
{
    if (status == 429) {
        set_detail(f, "too many tries (HTTP 429 at the %s)", f->req.what);
        fail(f, CC_FAIL_LOCKED);
        return true;
    }
    if (status >= 500 || status < 200) {
        set_detail(f, "HTTP %d at the %s", status, f->req.what);
        fail(f, CC_FAIL_SERVICE);
        return true;
    }
    return false;
}

static void unexpected(cc_flow_t *f, int status)
{
    set_detail(f, "HTTP %d at the %s, not expected", status, f->req.what);
    fail(f, CC_FAIL_SERVICE);
}

static void ask_tokens(cc_flow_t *f, const char *code)
{
    char *body = json_of("scope", "openid", "client_id", CC_CLIENT_ID, "grant_type", "authorization_code", "code",
                         code, "redirect_uri", CC_REDIRECT_URI, "code_verifier", f->verifier, NULL);
    if (!body) {
        out_of_memory(f);
        return;
    }
    next_request(f, ST_TOKEN, "token request", true, strdup(CC_AUTH_TOKEN_URL), body, NULL);
}

static bool at_redirect_uri(const char *location)
{
    size_t n = strlen(CC_REDIRECT_URI);
    return !strncmp(location, CC_REDIRECT_URI, n) && strchr("?&#", location[n]);
}

// Follow an answer's Location: back in the app with a code, or to another
// page, which `step` then takes.
static void follow(cc_flow_t *f, const char *location, int step, const char *what)
{
    if (at_redirect_uri(location)) {
        char *code = malloc(SECRET_CAP);
        if (!code) {
            out_of_memory(f);
            return;
        }
        if (kb_wa_url_param(location, "code", code, SECRET_CAP) && code[0]) {
            ask_tokens(f, code);
        } else {
            char why[40] = "";
            kb_wa_url_param(location, "error", why, sizeof(why));
            for (char *p = why; *p; p++) {
                if (!isalnum((unsigned char)*p) && *p != '_') {
                    *p = '\0';
                    break;
                }
            }
            set_detail(f, "no code in the answer (%s)", why[0] ? why : "no reason given");
            fail(f, CC_FAIL_SERVICE);
        }
        memset(code, 0, SECRET_CAP);
        free(code);
        return;
    }
    if (++f->hops > MAX_HOPS) {
        set_detail(f, "too many redirects");
        fail(f, CC_FAIL_SERVICE);
        return;
    }
    next_request(f, step, what, false, kb_wa_url_resolve(f->req.url, location), NULL, NULL);
}

static bool redirected(int status, const char *location)
{
    return status >= 300 && status < 400 && location && location[0];
}

static const char *cookie_of(const cc_flow_t *f, const char *name)
{
    char host[128];
    if (!kb_wa_url_host(CC_AUTH_BASE, host, sizeof(host))) {
        return NULL;
    }
    for (int i = 0; i < f->jar.n; i++) {
        if (!strcmp(f->jar.c[i].name, name) && !strcmp(f->jar.c[i].host, host)) {
            return f->jar.c[i].value;
        }
    }
    return NULL;
}

// The sign-in page came: its cookies are kept, and its address has the
// service's own state.
static void answer_page(cc_flow_t *f, int status, const char *location)
{
    if (redirected(status, location)) {
        follow(f, location, ST_PAGE, "sign-in page");
        return;
    }
    char state[512];
    const char *csrf = cookie_of(f, "_csrf");
    if (status != 200) {
        unexpected(f, status);
        return;
    }
    if (!csrf || !kb_wa_url_param(f->req.url, "state", state, sizeof(state))) {
        set_detail(f, csrf ? "no state in the sign-in page's address" : "no _csrf cookie from the sign-in page");
        fail(f, CC_FAIL_SERVICE);
        return;
    }
    char *body = json_of("client_id", CC_CLIENT_ID, "redirect_uri", CC_REDIRECT_URI, "tenant", TENANT,
                         "response_type", "code", "scope", SCOPE, "audience", AUDIENCE, "_csrf", csrf, "state", state,
                         "_intstate", "deprecated", "username", f->user, "password", f->password, "lang", "en",
                         "connection", CONNECTION, NULL);
    wipe_free(&f->user);
    wipe_free(&f->password);
    if (!body) {
        out_of_memory(f);
        return;
    }
    next_request(f, ST_PASSWORD, "password", true, strdup(CC_AUTH_BASE "/usernamepassword/login"), body, NULL);
}

// A page that asks for a second factor. False when it is another page.
static bool second_factor(cc_flow_t *f, const char *html)
{
    if (!html) {
        return false;
    }
    char *token = calloc(1, SECRET_CAP); // wiped as a string below, found or not
    if (!token) {
        out_of_memory(f);
        return true;
    }
    if (kb_wa_html_input(html, "mfa_token", token, SECRET_CAP) && token[0]) {
        wipe_free(&f->mfa_token); // the page can come again in one sign-in
        f->mfa_token = strdup(token);
        wipe_free(&token);
        if (!f->mfa_token) {
            out_of_memory(f);
        } else {
            f->sms = false;
            snprintf(f->methods, sizeof(f->methods), "classic");
            want_code(f, CC_FAIL_NONE);
        }
        return true;
    }
    wipe_free(&token);
    if (!strstr(html, "__g_config")) {
        return false;
    }
    // The page can come again in one sign-in: what the last one gave goes.
    wipe_free(&f->request_token);
    wipe_free(&f->service);
    wipe_free(&f->post_url);
    f->request_token = cc_page_setting(html, "requestToken");
    char *service = cc_page_setting(html, "serviceUrl");
    char *post = cc_page_setting(html, "postActionURL");
    if (!f->request_token || !service || !post) {
        set_detail(f, "the second factor's page lacks its settings");
        fail(f, CC_FAIL_SERVICE);
    } else {
        f->service = kb_wa_url_resolve(f->req.url, service);
        f->post_url = kb_wa_url_resolve(f->req.url, post);
        if (!f->service || !f->post_url) {
            out_of_memory(f);
        } else if (!cc_url_trusted(f->service) || !cc_url_trusted(f->post_url)) {
            set_detail(f, "the second factor's page names a host that isn't the service's");
            fail(f, CC_FAIL_SERVICE);
        }
    }
    free(service);
    free(post);
    if (f->state == CC_FLOW_FAILED) {
        return true;
    }
    size_t n = strlen(f->service);
    while (n && f->service[n - 1] == '/') {
        f->service[--n] = '\0';
    }
    return true;
}

// A request to the second factor's service.
static void ask_service(cc_flow_t *f, int step, const char *what, const char *path, char *body, const char *bearer)
{
    size_t n = strlen(f->service) + strlen(path) + 1;
    char *url = malloc(n);
    char *b = strdup(bearer ? bearer : "");
    if (!url || !b) {
        free(url);
        wipe_free(&body);
        wipe_free(&b);
        out_of_memory(f);
        return;
    }
    snprintf(url, n, "%s%s", f->service, path);
    next_request(f, step, what, true, url, body, b);
}

static void open_transaction(cc_flow_t *f)
{
    char *body = json_of("state_transport", "polling", NULL);
    if (!body) {
        out_of_memory(f);
        return;
    }
    ask_service(f, ST_START, "second factor", "/api/start-flow", body, f->request_token);
}

static void answer_password(cc_flow_t *f, int status, const char *location, const char *body)
{
    if (redirected(status, location)) {
        follow(f, location, ST_RESUME, "way back");
        return;
    }
    if (status == 200) {
        if (second_factor(f, body)) {
            if (f->state == CC_FLOW_SEND) {
                open_transaction(f);
            }
            return;
        }
        char *form = body ? cc_hidden_form(body) : NULL;
        if (!form) {
            out_of_memory(f);
        } else if (!form[0]) {
            free(form);
            set_detail(f, "a page the bridge can't answer after the password");
            fail(f, CC_FAIL_SERVICE);
        } else {
            next_request(f, ST_CALLBACK, "callback", true, strdup(CC_AUTH_BASE "/login/callback"), form, NULL);
            f->req.form = true;
        }
        return;
    }
    char code[40], name[40];
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    word_of(root, "code", code, sizeof(code));
    word_of(root, "name", name, sizeof(name));
    cJSON_Delete(root);
    if (!strcmp(code, "password_leaked")) {
        set_detail(f, "the service wants a new password (HTTP %d)", status);
        fail(f, CC_FAIL_PASSWORD);
    } else if (!strncmp(code, "too_many", 8) || !strcmp(name, "AnomalyDetected") || !strcmp(code, "unauthorized") ||
        !strcmp(code, "blocked_user")) {
        set_detail(f, "sign-in refused for now (HTTP %d, %.30s)", status, code[0] ? code : name);
        fail(f, CC_FAIL_LOCKED);
    } else if (trouble(f, status)) {
        // said there
    } else if (!strncmp(code, "invalid_user", 12) || !strcmp(name, "ValidationError")) {
        set_detail(f, "password rejected (HTTP %d)", status);
        fail(f, CC_FAIL_PASSWORD);
    } else {
        set_detail(f, "password not taken (HTTP %d, %.30s)", status, code[0] ? code : name[0] ? name : "no reason");
        fail(f, CC_FAIL_SERVICE);
    }
}

static void answer_resume(cc_flow_t *f, int status, const char *location, const char *body)
{
    if (redirected(status, location)) {
        follow(f, location, ST_RESUME, "way back");
    } else if (status == 200 && second_factor(f, body)) {
        if (f->state == CC_FLOW_SEND) {
            open_transaction(f);
        }
    } else if (status == 200) {
        set_detail(f, "a page the bridge can't answer at the %s", f->req.what);
        fail(f, CC_FAIL_SERVICE);
    } else {
        unexpected(f, status);
    }
}

static void take_tokens(cc_flow_t *f, const char *body)
{
    if (kb_wa_tokens_parse(body, &f->tokens) && f->tokens.refresh) {
        cc_scope_parse(body, f->scope);
        request_clear(&f->req);
        wipe_free(&f->mfa_token);
        f->state = CC_FLOW_DONE;
        f->fail = CC_FAIL_NONE;
        return;
    }
    kb_wa_tokens_free(&f->tokens);
    set_detail(f, "no tokens in the answer");
    fail(f, CC_FAIL_SERVICE);
}

static void wrong_code(cc_flow_t *f, int status, const char *why)
{
    set_detail(f, "code rejected (HTTP %d, %.30s)", status, why[0] ? why : "no reason");
    if (++f->tries >= CC_CODE_TRIES) {
        fail(f, CC_FAIL_CODE);
    } else {
        want_code(f, CC_FAIL_CODE);
    }
}

static bool forgotten(const char *why)
{
    return strstr(why, "expired") || strstr(why, "not_found") || !strcmp(why, "invalid_token");
}

static void answer_classic(cc_flow_t *f, int status, const char *body)
{
    if (status == 200) {
        take_tokens(f, body);
        return;
    }
    char why[40];
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    word_of(root, "error", why, sizeof(why));
    cJSON_Delete(root);
    if (status == 429 || !strncmp(why, "too_many", 8)) {
        set_detail(f, "too many tries (HTTP %d at the code)", status);
        want_code(f, CC_FAIL_LOCKED);
    } else if (status >= 500) {
        set_detail(f, "HTTP %d at the code", status);
        want_code(f, CC_FAIL_SERVICE);
    } else if (forgotten(why)) {
        set_detail(f, "the sign-in is too old (%.30s)", why);
        fail(f, CC_FAIL_EXPIRED);
    } else {
        wrong_code(f, status, why);
    }
}

// Append the strings of a JSON list to `out`, separated by commas.
static void list_names(const cJSON *list, char *out, size_t cap)
{
    const cJSON *m;
    cJSON_ArrayForEach(m, list)
    {
        size_t n = strlen(out);
        cJSON *o = cJSON_CreateObject();
        char word[16] = "";
        if (o && cJSON_AddItemReferenceToObject(o, "m", (cJSON *)m)) {
            word_of(o, "m", word, sizeof(word));
        }
        cJSON_Delete(o);
        if (word[0]) {
            snprintf(out + n, cap - n, "%s%s", n ? "," : "", word);
        }
    }
}

static bool has_word(const char *list, const char *word)
{
    size_t n = strlen(word);
    for (const char *p = list; (p = strstr(p, word)) != NULL; p += n) {
        if ((p == list || p[-1] == ',') && (!p[n] || p[n] == ',')) {
            return true;
        }
    }
    return false;
}

static void answer_start(cc_flow_t *f, int status, const char *body)
{
    if (trouble(f, status)) {
        return;
    }
    cJSON *root = status < 300 && body ? cJSON_Parse(body) : NULL;
    const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "transactionToken"));
    if (!t) {
        t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "transaction_token"));
    }
    if (!t || !t[0] || strlen(t) >= SECRET_CAP) {
        cJSON_Delete(root);
        set_detail(f, "the second factor didn't start (HTTP %d)", status);
        fail(f, CC_FAIL_SERVICE);
        return;
    }
    wipe_free(&f->transaction);
    f->transaction = strdup(t);
    const cJSON *account = cJSON_GetObjectItemCaseSensitive(root, "deviceAccount");
    f->methods[0] = '\0';
    list_names(cJSON_GetObjectItemCaseSensitive(account, "methods"), f->methods, sizeof(f->methods));
    if (!f->methods[0]) {
        list_names(cJSON_GetObjectItemCaseSensitive(account, "availableMethods"), f->methods, sizeof(f->methods));
    }
    // A transaction for setting a factor up, on an account that has none.
    bool enrol = cJSON_IsString(cJSON_GetObjectItemCaseSensitive(root, "enrollmentTxId")) && !f->methods[0];
    if (!f->methods[0]) {
        list_names(cJSON_GetObjectItemCaseSensitive(root, "availableAuthenticationMethods"), f->methods,
                   sizeof(f->methods));
    }
    cJSON_Delete(root);
    wipe_free(&f->request_token);
    if (!f->transaction) {
        out_of_memory(f);
        return;
    }
    if (enrol) {
        set_detail(f, "the account's two-factor authentication isn't set up yet");
        fail(f, CC_FAIL_FACTOR);
        return;
    }
    // An account with both can always use its app.
    f->sms = has_word(f->methods, "sms") && !has_word(f->methods, "otp") && !has_word(f->methods, "push") &&
             !has_word(f->methods, "pn");
    if (f->sms) {
        ask_service(f, ST_TEXT, "text message", "/api/send-sms", NULL, f->transaction);
    } else {
        want_code(f, CC_FAIL_NONE);
    }
}

static void answer_text(cc_flow_t *f, int status, const char *body)
{
    char why[40];
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    word_of(root, "errorCode", why, sizeof(why));
    cJSON_Delete(root);
    if (status >= 200 && status < 300) {
        set_detail(f, "text message asked for");
        want_code(f, CC_FAIL_NONE);
    } else if (status == 429 || !strncmp(why, "too_many", 8)) {
        // An earlier one may still arrive, so its code can be entered.
        set_detail(f, "no more text messages for now (HTTP %d, %.20s)", status, why);
        want_code(f, CC_FAIL_SMS);
    } else if (f->resend && (status == 401 || forgotten(why))) {
        set_detail(f, "the sign-in is too old (HTTP %d, %.20s)", status, why);
        fail(f, CC_FAIL_EXPIRED);
    } else {
        // This request was never seen with Panasonic, which may text the
        // code by itself: the person is asked for it all the same.
        set_detail(f, "text message not confirmed (HTTP %d, %.20s)", status, why);
        want_code(f, CC_FAIL_NONE);
    }
}

static void look(cc_flow_t *f)
{
    ask_service(f, ST_LOOK, "code's result", "/api/transaction-state", NULL, f->transaction);
}

static void answer_verify(cc_flow_t *f, int status, const char *body)
{
    if (status >= 200 && status < 300) {
        f->looks = 0;
        look(f);
        return;
    }
    char why[40];
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    word_of(root, "errorCode", why, sizeof(why));
    cJSON_Delete(root);
    if (status == 429 || !strncmp(why, "too_many", 8)) {
        set_detail(f, "too many tries (HTTP %d at the code)", status);
        want_code(f, CC_FAIL_LOCKED);
    } else if (status >= 500) {
        set_detail(f, "HTTP %d at the code", status);
        want_code(f, CC_FAIL_SERVICE);
    } else if (status == 401 || forgotten(why)) {
        set_detail(f, "the sign-in is too old (HTTP %d, %.20s)", status, why);
        fail(f, CC_FAIL_EXPIRED);
    } else {
        wrong_code(f, status, why);
    }
}

static void answer_look(cc_flow_t *f, int status, const char *body)
{
    if (trouble(f, status)) {
        return;
    }
    cJSON *root = status < 300 && body ? cJSON_Parse(body) : NULL;
    char state[16];
    word_of(root, "state", state, sizeof(state));
    const char *sign = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "token"));
    if (!strcmp(state, "accepted") && sign) {
        size_t cap = 3 * strlen(sign) + 32;
        char *form = calloc(1, cap);
        if (!form || !kb_wa_form_add(form, cap, "accepted", "true") || !kb_wa_form_add(form, cap, "signature", sign)) {
            wipe_free(&form);
            out_of_memory(f);
        } else {
            char *url = f->post_url;
            f->post_url = NULL;
            next_request(f, ST_ACCEPTED, "accepted code", true, url, form, NULL);
            f->req.form = true;
        }
    } else if (!strcmp(state, "rejected")) {
        set_detail(f, "the service rejected the sign-in after the code");
        fail(f, CC_FAIL_EXPIRED);
    } else if (status < 300 && ++f->looks < MAX_LOOKS) {
        look(f);
        f->req.wait_ms = LOOK_EVERY_MS;
    } else {
        set_detail(f, "no decision about the code (HTTP %d)", status);
        fail(f, CC_FAIL_SERVICE);
    }
    cJSON_Delete(root);
}

cc_flow_t *cc_flow_new(const char *user, const char *password, const uint8_t random[64])
{
    cc_flow_t *f = calloc(1, sizeof(*f));
    char *url = malloc(URL_CAP);
    if (!f || !url) {
        free(f);
        free(url);
        return NULL;
    }
    char challenge[KB_WA_PKCE_LEN], state[KB_WA_PKCE_LEN];
    f->user = strdup(user);
    f->password = strdup(password);
    snprintf(url, URL_CAP, "%s", CC_AUTH_BASE "/authorize?");
    char *query = url + strlen(url);
    size_t cap = URL_CAP - strlen(url);
    query[0] = '\0';
    bool ok = f->user && f->password && kb_wa_pkce(random, f->verifier, challenge) &&
              kb_wa_random_token(random + 32, state) && kb_wa_form_add(query, cap, "scope", SCOPE) &&
              kb_wa_form_add(query, cap, "audience", AUDIENCE) && kb_wa_form_add(query, cap, "protocol", "oauth2") &&
              kb_wa_form_add(query, cap, "response_type", "code") &&
              kb_wa_form_add(query, cap, "code_challenge", challenge) &&
              kb_wa_form_add(query, cap, "code_challenge_method", "S256") &&
              kb_wa_form_add(query, cap, "auth0Client", CC_AUTH0_CLIENT) &&
              kb_wa_form_add(query, cap, "client_id", CC_CLIENT_ID) &&
              kb_wa_form_add(query, cap, "redirect_uri", CC_REDIRECT_URI) &&
              kb_wa_form_add(query, cap, "state", state);
    if (!ok) {
        free(url);
        cc_flow_free(f);
        return NULL;
    }
    next_request(f, ST_AUTHORIZE, "authorization request", false, url, NULL, NULL);
    f->req.discard = true;
    return f;
}

void cc_flow_free(cc_flow_t *f)
{
    if (!f) {
        return;
    }
    request_clear(&f->req);
    kb_wa_jar_clear(&f->jar);
    kb_wa_tokens_free(&f->tokens);
    wipe_free(&f->user);
    wipe_free(&f->password);
    wipe_free(&f->mfa_token);
    wipe_free(&f->service);
    wipe_free(&f->post_url);
    wipe_free(&f->request_token);
    wipe_free(&f->transaction);
    memset(f, 0, sizeof(*f));
    free(f);
}

void cc_flow_answer(cc_flow_t *f, int status, const char *location, const char *body)
{
    if (f->state != CC_FLOW_SEND) {
        return;
    }
    switch (f->step) {
    case ST_VERIFY:
        answer_verify(f, status, body);
        return;
    case ST_CLASSIC:
        answer_classic(f, status, body);
        return;
    case ST_TEXT:
        answer_text(f, status, body);
        return;
    case ST_PASSWORD:
        answer_password(f, status, location, body);
        return;
    default:
        break;
    }
    if (trouble(f, status)) {
        return;
    }
    switch (f->step) {
    case ST_AUTHORIZE:
        if (redirected(status, location)) {
            follow(f, location, ST_PAGE, "sign-in page");
            f->req.discard = f->step == ST_PAGE;
        } else {
            unexpected(f, status);
        }
        break;
    case ST_PAGE:
        answer_page(f, status, location);
        f->req.discard = f->step == ST_PAGE;
        break;
    case ST_CALLBACK:
    case ST_RESUME:
    case ST_ACCEPTED:
        answer_resume(f, status, location, body);
        break;
    case ST_TOKEN:
        if (status == 200) {
            take_tokens(f, body);
        } else {
            char why[40];
            cJSON *root = body ? cJSON_Parse(body) : NULL;
            word_of(root, "error", why, sizeof(why));
            cJSON_Delete(root);
            set_detail(f, "token request refused (HTTP %d, %.20s)", status, why[0] ? why : "no reason");
            fail(f, CC_FAIL_SERVICE);
        }
        break;
    case ST_START:
        answer_start(f, status, body);
        break;
    case ST_LOOK:
        answer_look(f, status, body);
        break;
    default:
        unexpected(f, status);
        break;
    }
}

void cc_flow_lost(cc_flow_t *f)
{
    if (f->state != CC_FLOW_SEND) {
        return;
    }
    set_detail(f, "no answer at the %s", f->req.what);
    if (f->step == ST_VERIFY || f->step == ST_CLASSIC || f->step == ST_TEXT) {
        want_code(f, CC_FAIL_SERVICE);
    } else {
        fail(f, CC_FAIL_SERVICE);
    }
}

void cc_flow_code(cc_flow_t *f, const char *code)
{
    if (f->state != CC_FLOW_CODE) {
        return;
    }
    char *body;
    if (f->mfa_token) {
        body = json_of("grant_type", GRANT_MFA, "client_id", CC_CLIENT_ID, "mfa_token", f->mfa_token, "otp", code,
                       NULL);
        if (!body) {
            out_of_memory(f);
            return;
        }
        next_request(f, ST_CLASSIC, "code", true, strdup(CC_AUTH_TOKEN_URL), body, NULL);
        return;
    }
    body = json_of("type", "manual_input", "code", code, NULL);
    if (!body) {
        out_of_memory(f);
        return;
    }
    ask_service(f, ST_VERIFY, "code", "/api/verify-otp", body, f->transaction);
}

void cc_flow_text_again(cc_flow_t *f)
{
    if (f->state != CC_FLOW_CODE || !f->sms) {
        return;
    }
    f->resend = true;
    ask_service(f, ST_TEXT, "text message", "/api/send-sms", NULL, f->transaction);
}

// ---- Renewal ------------------------------------------------------------------------

char *cc_renew_body(const char *refresh_token, const char *scope)
{
    return json_of("scope", scope && scope[0] ? scope : SCOPE, "client_id", CC_CLIENT_ID, "refresh_token",
                   refresh_token, "grant_type", "refresh_token", NULL);
}

void cc_scope_parse(const char *json, char out[CC_SCOPE_LEN])
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "scope"));
    snprintf(out, CC_SCOPE_LEN, "%s", s && strlen(s) < CC_SCOPE_LEN ? s : "");
    cJSON_Delete(root);
}
