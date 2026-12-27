# Daikin Onecta protocol

Daikin air conditioners and air purifiers sold in Europe, the Middle East and Africa are registered in the **Daikin Onecta** app. The adapters built into units since about 2020 (BRP069C4x and its relatives) have no control interface on the home network, so Daikin's cloud is the only way to them. The service is JSON over HTTPS with bearer tokens. This page is the spec of the `onecta` integration (`components/kb_int_onecta`).

Daikin adapters that do answer on the home network belong to the `daikin` integration ([daikin-protocols.md](daikin-protocols.md)), also when they are registered in the app. Units of Daikin's apps for other regions (North America, Japan, Taiwan, Asia, Australia) aren't in this cloud.

**No account and no unit has been tried.** The only requests ever sent to the service were three without an account, to see whether its hosts answer an ESP32 ([Hosts](#hosts)). What follows was read from Daikin's published documentation, from other people's clients, from their issues and from answers of real units that their users posted ([Sources](#sources)). The bridge is therefore built to explain itself in the log, and reports from people with these units decide what is right ([What testers should report](#what-testers-should-report)).

Marking used below: **documented** = in Daikin's developer documentation; **seen** = a source reports or posts the service's own answer; **read** = taken from a client's code or notes; **inferred** = concluded, not stated anywhere; **unknown** = needs an account or a unit.

## Sources

| | What | Used for |
|---|---|---|
| D | Daikin's developer documentation and its OpenAPI file (© Daikin Europe N.V.), as copied in jwillemsen/daikin_onecta `docs/onecta-api/` on 2026-10-01 | The API, its values, its errors |
| M | [mp-consulting/homebridge-daikin-cloud](https://github.com/mp-consulting/homebridge-daikin-cloud) at `170a506` (1.8.6, 2026-12-26), Apache-2.0 and MIT | The app's sign-in without a browser, the push channel |
| R | [ftagsold/ha_onecta](https://github.com/ftagsold/ha_onecta) at `988854e` (2026-12-06), MIT | A second client with the app's sign-in; TLS from a stack that is neither a browser's nor the app's |
| H | [jwillemsen/daikin_onecta](https://github.com/jwillemsen/daikin_onecta) at `b1efc36` (GPL-3.0) and its library [daikin-onecta](https://github.com/jwillemsen/daikin-onecta) 0.7.11 (MIT) | Answers of real units, air purifiers, quirks; developer portal only |
| A | [Apollon77/daikin-controller-cloud #160](https://github.com/Apollon77/daikin-controller-cloud/issues/160) | What happens to refresh tokens |

No code was taken from any of them.

## In the bridge

| | |
|---|---|
| Integration id | `onecta` |
| Brand / app line | Daikin Onecta / Daikin Onecta |
| Maker | Daikin |
| Protocol shown | Onecta |
| Account | Email address and password of the Onecta app. Accounts made with Google, Apple or Facebook have no password here and can't be used |
| Password | Kept, only to sign in again when the service no longer takes the refresh token ([Tokens](#tokens)); the sign-in sheet says so |
| Bridges | Full only (TLS, size of the list) |
| Unit ID | `onecta:<MAC of the gateway>`, 12 lower-case hex digits. Without a MAC address, `onecta:` and 16 hex digits of a hash of the gateway's `id`. The MAC address that kb_core gets to compare is written with colons, as `daikin` writes it, or the rule in the row "One device, two integrations" never matches |
| Kinds | `climate` for air conditioners, `air_purifier` for air purifiers. Heat pumps, hot water tanks, gas boilers and hubs are listed as unsupported |
| `cloud_only` | true |
| `keeps_tls` | false: the push channel isn't used, and each job closes its connection |
| One device, two integrations | `yields`: a unit that the `daikin` integration reaches on the home network is listed there alone. The other way round, the row in which `daikin` says that an adapter has no local interface goes once the account lists the unit ([architecture.md](architecture.md#one-device-two-integrations)) |
| Status | One list for the whole account every 5 minutes, shared by its units |
| Not shown | Energy, humidifier level, outdoor unit's quiet mode, holiday mode, error codes |

**Why the MAC address.** The gateway's `id` is the cloud's: a gateway that is removed from the account and added again gets a new one (read, H). The MAC address comes from the hardware, and with 19 characters the ID fits Matter's 32. The current `id` is kept in the unit's object for the commands and replaced when a list shows another one for the same MAC address.

## Hosts

| Host | For | Receives |
|---|---|---|
| `https://cdc.daikin.eu` | Sign-in (SAP Customer Data Cloud, formerly Gigya) | The password, the login token |
| `https://idp.onecta.daikineurope.com` | Tokens | The authorization code, the refresh token, the app's client secret |
| `https://api.onecta.daikineurope.com` | Units, commands | The access token |
| `wss://wsapi.onecta.daikineurope.com` | Push ([not used](#push)) | The access token |

`https://id.daikin.eu` appears as origin and referrer only; nothing is sent there. No redirect is followed: the two that matter are read, never requested. A secret goes to the host in its row and nowhere else.

**Certificates** (from the public certificate logs, 2026-12-27): Amazon issues them, one wildcard for `*.onecta.daikineurope.com` (`Amazon RSA 2048 M01`, until 2027-03-17) and one for `cdc.daikin.eu` (`Amazon RSA 2048 M01` until 2027-01-01, and a newer one until 2027-05-19). M01 leads to Amazon Root CA 1, which is in ESP-IDF's common bundle; which root the newer one for `cdc` leads to wasn't seen, so a certificate error there is worth its own line in the log. Certificate checks stay on.

**TLS and the filter in front.** The hosts are behind Amazon's CloudFront, `idp` with TLS 1.3 (seen, M #6). One person's Node.js client got a complete handshake and then not one byte from `idp`, later from `cdc`, while `curl` on the same machine at the same moment worked; at night the same client worked too (M #6). The guess there is a bot filter that weighs the TLS fingerprint, the User-Agent and the address together; nobody confirmed it. R leaves the public description document of `idp` alone since it never answers on some networks (read). Against a general block of unusual clients speaks R: a Rust client with its own TLS stack and the User-Agent `ha-onecta` works with `idp`, `api` and `wsapi`, tried with eight devices by its README. It says nothing about `cdc`, where that client uses a browser. **An ESP32 is let through** (seen, 2026-12-27, one home network, two rounds): with ESP-IDF's TLS, checked certificates and the bridge's own User-Agent, all three hosts answered within a second, as they answered a computer. `cdc` refused a made-up site key (`errorCode` 400002), `idp` made-up identifiers (HTTP 403 `invalid_client`), `api` a request without a token (HTTP 401). That says nothing about the sign-in itself, nor about other networks. The bridge treats a host that takes a request and stays silent as its own case, and names the host in the log.

## Requests

Every request carries the bridge's own name, `User-Agent: KazeBridge32/<version>`. M sends `okhttp/4.12.0`, since silence and a browser's name both failed in #6; the hosts answered the bridge under either name. No `Accept-Encoding` is sent, so that answers come uncompressed. The time limit is 30 seconds, 60 for a renewal, and 40 for all five steps of a sign-in together.

## Sign-in

The app opens a web page for the sign-in. These are the page's own requests, without the page (read, M; its author and a contributor used them with real accounts in 2026, the last report with four units in November). `{key}`, `{client}` and `{secret}` are the app's site key, client ID and client secret: `OC_APP_KEY` in `onecta_session.c`, and `onecta-app.json`. They name the app, not a person, and are the same in every copy of it. They were read in [homebridge-daikin-cloud](https://github.com/mp-consulting/homebridge-daikin-cloud/blob/170a506/src/api/daikin-types.ts) (`DAIKIN_MOBILE_CONFIG`), where they are public; [doimus-onecta](https://github.com/doimushome/doimus-onecta) has the same ones. A build with an empty key leaves the integration out.

`{scope}` is `openid onecta:onecta.application offline_access`, `{redirect}` is `daikinunified://cdc/` with its slash.

| | Request | Used from the answer |
|---|---|---|
| 1 | `GET https://cdc.daikin.eu/oidc/op/v1.0/{key}/authorize` with `client_id={client}`, `redirect_uri={redirect}`, `response_type=code`, `scope={scope}`, `code_challenge`, `code_challenge_method=S256`, `state` (32 random hex digits) | 302. `context` from the query of `Location`, percent-decoded. An `error` there ends the sign-in |
| 2 | `GET https://cdc.daikin.eu/accounts.webSdkBootstrap` with `apiKey={key}`, `pageURL={page 1}`, `sdk=js_latest`, `sdkBuild=18305`, `format=json`; headers `Accept: */*`, `Origin: https://id.daikin.eu`, `Referer: https://id.daikin.eu/` | Only the cookies: name and value of each `Set-Cookie`. The body is dropped unread |
| 3 | `POST https://cdc.daikin.eu/accounts.login`, form ([below](#the-login-form)); headers as in 2 and `Cookie` | JSON: `errorCode`, `errorMessage`, `sessionInfo.login_token` |
| 4 | `GET https://cdc.daikin.eu/oidc/op/v1.0/{key}/authorize/continue` with `context` and `login_token`; headers `Referer: https://id.daikin.eu/` and `Cookie`, now also `glt_{key}={login token}` | 302. `code` from the query of `Location`, percent-decoded; or `error` and `error_description` |
| 5 | `POST https://idp.onecta.daikineurope.com/v1/oidc/token`, header `Authorization: Basic base64({client}:{secret})`, form `grant_type=authorization_code`, `code`, `redirect_uri={redirect}`, `code_verifier` | `access_token`, `refresh_token`, `token_type`, `expires_in`, `scope` |

- All query and form values are percent-encoded. `{page 1}` is itself an address with encoded values: `https://id.daikin.eu/cdc/onecta/oidc/proxy.html?context={context}&client_id={client}&mode=login&scope={scope}&gig_skipConsent=true`.
- The cookies of step 2 go into steps 3 and 4, together with one the page's script would set: `gig_bootstrap_{key}=cdc_ver4`.
- `Location` in step 4 begins with `daikinunified://`. It is read, never opened.
- The `state` of step 1 comes back with the code. M doesn't look at it; the bridge compares it when it is there.
- One context serves one sign-in. When a sign-in is repeated, everything starts at step 1 with a new PKCE pair: a code from an old context was refused with `invalid_grant` (seen, M #37).
- `context`, `login_token` and the tokens have no documented length. Request lines may pass 2 KB; the send buffer holds 8 KB, and a longer one is refused with a line in the log rather than cut. `Location` and `Set-Cookie` are single header lines, which ESP-IDF's client puts together from as many reads as they take; a cookie that can't be kept has its own line in the log.

### The login form

`loginID`, `password`, `sessionExpiration=31536000`, `targetEnv=jssdk`, `include=profile,data,emails,subscriptions,preferences,` (with the last comma), `includeUserInfo=true`, `loginMode=standard`, `lang=en`, `APIKey={key}`, `source=showScreenSet`, `sdk=js_latest`, `authMode=cookie`, `sdkBuild=18305`, `format=json`, `pageURL=https://id.daikin.eu/cdc/onecta/oidc/registration-login.html?gig_client_id={client}` and `riskContext`.

`riskContext` is a JSON object with the keys `b0` to `b13`, in which the page's script describes the browser (its name, the screen, the time of day, permissions) for the service's risk rating. M, whose sign-in is the only one of this kind that worked with real accounts, sends made-up values and the time. Whether the service wants the field at all is unknown. The bridge leaves it out: it has no browser to describe. This is the one difference from M's requests, so if sign-ins are refused that work in the app, it is the first thing to look at.

The answer holds the person's profile. The bridge reads the three fields above, wipes the rest from its memory, and never writes the answer to the log.

### Refusals

`accounts.login` answers HTTP 200 for nearly everything; `errorCode` decides. The meanings come from the constants of another client for the same service, [graze/gigya-client](https://github.com/graze/gigya-client) (read); only 0 and 206001 were seen with Daikin.

| `errorCode` | Meaning | The bridge |
|---|---|---|
| 0 | Signed in | Goes on; without a `login_token` it fails as "unexpected answer" |
| 206001 | The registration isn't finished: a consent or a field is missing (seen, M #3, #37). Accounts made elsewhere get it | `KB_ACCOUNT_TERMS`: finish it in the Onecta app. A `login_token` may come along; it isn't used |
| 206002 | The email address isn't confirmed | As 206001 |
| 403042, 403047 | Wrong address or password | `ESP_ERR_INVALID_ARG` |
| 401020, 401021 | The service wants a CAPTCHA solved | `KB_ACCOUNT_LOCKED`. The bridge can't show one |
| 403120, 403048 | Too many failed tries, too many requests | `KB_ACCOUNT_LOCKED` |
| 403100 | The password must be changed | `KB_ACCOUNT_TERMS` |
| 403101, 403102 | Two-step verification | Failure with its own reason in the log. Whether Daikin offers it is unknown |
| Other 400000 to 499999 | The request or the account was refused | Failure, never repeated by itself |
| 500000 and up | The service has a problem | Failure, try again later |

- **M finishes a pending registration by itself** (`accounts.register` with a made-up name, a country and the consent to the privacy notice). The bridge never does: the consent is the person's to give.
- **A password is sent once per press of Sign In**, and once each time the bridge signs in again by itself ([Tokens](#tokens)). Nothing repeats step 3, neither the bridge nor the HTTP client below it: refused tries count towards a lock.
- **CAPTCHA.** R's author met one in the web page and gives the service's risk rating as the reason; a real browser rarely sees it, and it goes away after a while. How often a client without a browser gets one is unknown. One open report of M (#44, December 2026) is a sign-in that ends in an answer without the expected fields, cause unknown.

### Tokens

**The session lives on its tokens** as long as each renewal gets through. The code of both clients shows it: M before 1.8.6 had no way back to the password while it ran, and R starts from its stored refresh token, in one of its two modes without any password. How long such a session lasts in practice nobody has written down: M today, R in its usual mode and the clients made after M all keep the password too, and sign in again when the refresh token is refused. So does the bridge (user's decision, 2026-12-27): it keeps the email address and the password for that alone, and the sign-in sheet says so.

| | |
|---|---|
| Access token | A JWT. Its lifetime comes in `expires_in`; an hour with the developer portal's tokens (seen, A, H), unknown for the app's. Its `exp` says the same |
| Refresh token | Comes with `offline_access`. Its lifetime is unknown: no source has a number |
| Renewal | `POST https://idp.onecta.daikineurope.com/v1/oidc/token` with the header of step 5, form `grant_type=refresh_token`, `refresh_token` |
| Rotation | With the developer portal's tokens **each renewal returns a new refresh token, and the old one is refused afterwards** (seen, A; read, three clients). For the app's tokens both M and R store a new one when it comes, and keep the old one when it doesn't |
| A lost answer | In A, a renewal ran into the client's time limit; the next one, with the same token, got `invalid_grant` ("… is revoked"). It happened twice to that person within three days, with a time limit of 3.5 seconds. So the service had renewed, and the new token was gone with the answer |
| In reserve (inferred, untested) | The `login_token` of step 3 looks like the session of the web page: the form asks for a year (`sessionExpiration`), and step 4 hands it over as a cookie. It may do steps 1, 2, 4 and 5 again without the password. It isn't used or stored: the stored password does the same, and is what the person agreed to |
| Refused | HTTP 400 `{"error":"invalid_grant","error_description":"…"}` (seen). R takes 401 for the same |
| Identifiers refused | HTTP **403** `{"error":"invalid_client","error_description":"Client authentication failed."}` (seen, with made-up ones). So the body's `error` decides before the status does |

So:

- Only the session's one task renews, five minutes before the end, on a new connection, with a time limit of 60 seconds. The HTTP client below must not repeat the request.
- **The new refresh token is stored before the new access token is used.**
- When the answer is lost, the bridge asks once more within ten seconds with the same token. Some services take an old token again for a short time; whether this one does is unknown, and A suggests that it doesn't after an hour. Nothing is lost by asking: without the new token only the password helps.
- Any other failure (no connection, 5xx, 403 without a known `error`, an answer that isn't JSON) keeps the tokens. The next try comes after two minutes, then five, then every ten.
- **Only `invalid_grant` ends the session.** The tokens are erased, and the bridge signs in with the stored password, five steps as above. Rules for that, since every refusal counts towards a lock:
  - at most once an hour, whatever comes of it; after ten minutes when it stopped before the password went out;
  - after six hours when the account is locked or something is left to do in the app;
  - **never again once the password was refused**, until the person signs in or the bridge restarts. The account then says so.
- A backup holds the password but no tokens, so a restored bridge signs in with its first request.
- `invalid_client` means that Daikin no longer takes the app's identifiers. The tokens stay, and [newer identifiers](#when-the-identifiers-change) are looked for.
- An API request refused with 401 renews once and is repeated once, at most once an hour.

The remaining gap is a power cut in the moment between the service's renewal and the bridge's write to flash. The next renewal is then refused, and the stored password starts a new session.

### When the identifiers change

Daikin can withdraw the app's client ID and secret, as it did with others in July 2024. A bridge in use then needs no new firmware, only a change to one file in this repository:

- `components/kb_int_onecta/onecta-app.json` is built into the firmware, and the website serves the same file at `https://kazebridge32.ctsite.cc/firmware/onecta-app.json` (`KB_ONECTA_APP_URL`). The address is frozen: bridges from 1.0.2-beta.4 on read it.
- `{"schema": 1, "revision": 1, "client": "…", "secret": "…", "source": "…"}`. **The highest revision counts**, whether it is built in, stored or on the site. Client and secret are letters, digits and `-._~`, at most 64 and 160 characters; `source` says where they were read and is for people.
- **The site key and the hosts aren't in it.** They stay as they are in the firmware, so whoever controls that file can stop the sign-in but can't have the password sent to another place. That is why the file isn't signed.
- **The bridge reads it only when Daikin refuses its identifiers:** `invalid_client` from the token host, or `unauthorized_client`, `invalid_client` or `invalid_request` in step 1's `Location` (`errorCode`). It then asks at most once an hour, or once a minute while a person is signing in, over HTTPS with the certificate checked, without a version, an account or anything else about the bridge.
- **With a newer revision** the renewal is repeated once. When only the secret has changed, the tokens go on. When the client ID has too, they end, and the stored password starts a new session, as above. The identifiers are stored with the tokens; a sign-out forgets both.
- **Without one** the account says so, no password is sent, and Daikin is asked again after six hours, or at once when a newer revision turns up.

To change them: edit the file, raise `revision`, name the source, and push to `main`. The site has it a few minutes later (`.github/workflows/pages.yml`), and each bridge within the hour. It doesn't help when Daikin changes the sign-in itself or the site key; that takes a new version of the firmware.

Seen on 2026-12-27, without an account: an unknown client ID gives step 1's 302 to `proxy.html?mode=error&errorMessage=The+client+was+not+found.&errorCode=unauthorized_client`; an address the client isn't registered with gives `errorCode=invalid_request`; an unknown site key gives HTTP 200 with `errorCode` 400093 in the body and no `Location`; a wrong secret gives HTTP 403 `invalid_client`, and a made-up code with the right one HTTP 400 `invalid_grant`.

**Signing out** forgets everything on the bridge and sends nothing. The app on the phone has tokens of its own and stays signed in (read, for the developer portal's tokens).

## API requests

Base: `https://api.onecta.daikineurope.com/v1`. Headers: `Authorization: Bearer {access token}`, `Accept: application/json`, and `Content-Type: application/json` with a body.

| | Request | Answer |
|---|---|---|
| All units | `GET /gateway-devices` | 200, an array ([Units](#units)) |
| A command | `PATCH /gateway-devices/{id}/management-points/{embeddedId}/characteristics/{name}` | 204 without a body |

| Status | Body's `code` | Meaning (documented) | The bridge |
|---|---|---|---|
| 400 | `READ_ONLY_CHARACTERISTIC` | Can't be set now: the unit's state, a firmware update, holiday mode | The command fails; the list is read again |
| 400 | `INVALID_CHARACTERISTIC_VALUE` | Outside the range | The same |
| 401 | | The access token | Renews ([Tokens](#tokens)) |
| 403 | | Not described. H takes it as 401 does | Tokens stay; the list waits ten minutes |
| 404 | `GATEWAY_DEVICE_MISSING`, `MANAGEMENT_POINT_MISSING`, `CHARACTERISTIC_MISSING` | The unit left the account, or never had this | The command fails; the list is read again |
| 409 | `MANAGEMENT_POINT_BLOCKED` | Busy, or a firmware update that must be made first | The command fails |
| 422 | `INVALID_REQUEST` | The path doesn't exist on this unit | The command fails |
| 429 | | Too many requests | Below |
| 5xx | | | A command is repeated once after two seconds, the list waits for its next turn |

Errors have the form `{"code":"…","message":"…"}`.

**How many requests.** The developer portal's limit is 200 a day (documented) and 20 a minute (seen in a log, H #358; M's documentation shows 10). For the app's tokens no source is official: M's documentation says 3,000 a day, a comment in its code 5,000. Answers carry the limit in headers whose names differ between the clients: `X-RateLimit-Limit-day` and `X-RateLimit-Remaining-day`, the same with `-minute`, and `RateLimit-Reset` (read, M, H); `X-RateLimit-Remaining` or `RateLimit-Remaining` (read, R). The bridge reads what comes, in any case of letters, and does without when nothing does:

- The list every 5 minutes is 288 requests a day for any number of units.
- When a day's limit below 1,000 is reported, or fewer than 100 requests remain, the list is read every 30 minutes.
- **A scene over several units is many commands at once**: five units with three changes each are 15 requests within seconds, near the limit of a minute. While `X-RateLimit-Remaining-minute` says fewer than three, the commands wait until the minute is over; without the header, the account sends at most 15 in any minute, and the first ones at once.
- After 429, all requests stop for `Retry-After` seconds, 60 without it, at most a day. Commands that were waiting go out afterwards when the pause is two minutes or less; otherwise they fail at once, with the pause as the unit's error.
- The log has a line with both numbers after the first list of each start, since that is what nobody knows.

## Units

`GET /gateway-devices` answers with one object per gateway, which is the adapter and what hangs on it. A shortened example, made up in the shape of a wall unit with a BRP069C4x:

```json
[{
  "_id": "00000000-0000-4000-8000-000000000001",
  "deviceModel": "dx4",
  "type": "dx4",
  "isCloudConnectionUp": {"settable": false, "value": true},
  "managementPoints": [
    {"embeddedId": "gateway", "managementPointType": "gateway", "managementPointCategory": "secondary",
     "modelInfo": {"settable": false, "value": "BRP069C4x"},
     "firmwareVersion": {"settable": false, "value": "2_6_2"},
     "ipAddress": {"settable": false, "value": "192.0.2.10"},
     "macAddress": {"settable": false, "value": "02:00:00:00:00:01"}},
    {"embeddedId": "climateControl", "managementPointType": "climateControl",
     "managementPointSubType": "mainZone", "managementPointCategory": "primary",
     "name": {"settable": true, "maxLength": 20, "value": "Living Room"},
     "onOffMode": {"settable": true, "values": ["on", "off"], "value": "on"},
     "operationMode": {"settable": true, "values": ["fanOnly", "heating", "cooling", "auto", "dry"], "value": "cooling"},
     "temperatureControl": {"ref": "#temperatureControl", "settable": true, "value": {"operationModes": {
       "heating": {"setpoints": {"roomTemperature": {"settable": true, "value": 21, "minValue": 10, "maxValue": 31, "stepValue": 0.5, "unit": "°C"}}},
       "cooling": {"setpoints": {"roomTemperature": {"settable": true, "value": 25.5, "minValue": 18, "maxValue": 33, "stepValue": 0.5, "unit": "°C"}}},
       "auto": {"setpoints": {"roomTemperature": {"settable": true, "value": 24, "minValue": 18, "maxValue": 30, "stepValue": 0.5, "unit": "°C"}}}}}},
     "fanControl": {"ref": "#fanControl", "settable": true, "value": {"operationModes": {
       "cooling": {
         "fanSpeed": {
           "currentMode": {"settable": true, "value": "fixed", "values": ["auto", "quiet", "fixed"]},
           "modes": {"fixed": {"settable": true, "value": 3, "minValue": 1, "maxValue": 5, "stepValue": 1}}},
         "fanDirection": {
           "horizontal": {"currentMode": {"settable": true, "value": "stop", "values": ["stop", "swing"]}},
           "vertical": {"currentMode": {"settable": true, "value": "swing", "values": ["stop", "swing", "windNice"]}}}},
       "dry": {
         "fanSpeed": {"currentMode": {"settable": true, "value": "auto", "values": ["auto"]}}}}}},
     "powerfulMode": {"settable": true, "values": ["on", "off"], "value": "off"},
     "sensoryData": {"ref": "#sensoryData", "settable": false, "value": {
       "roomTemperature": {"settable": false, "value": 26, "minValue": -9, "maxValue": 39, "stepValue": 1, "unit": "°C"},
       "outdoorTemperature": {"settable": false, "value": 31.5, "minValue": -9, "maxValue": 39, "stepValue": 0.5, "unit": "°C"}}},
     "schedule": {"ref": "#schedule", "settable": true, "value": {}},
     "errorCode": {"settable": false, "value": "00"}},
    {"embeddedId": "indoorUnit", "managementPointType": "indoorUnit", "managementPointCategory": "secondary",
     "modelInfo": {"settable": false, "value": "FTXM35R"}}
  ],
  "embeddedId": "000000001",
  "timestamp": "2026-01-01T00:00:00.000Z",
  "id": "00000000-0000-4000-8000-000000000001"
}]
```

A heat pump, only as much of it as it takes to recognise one:

```json
{"_id": "00000000-0000-4000-8000-000000000003", "deviceModel": "Altherma",
 "isCloudConnectionUp": {"settable": false, "value": true},
 "managementPoints": [
   {"embeddedId": "0", "managementPointType": "gateway",
    "modelInfo": {"settable": false, "value": "BRP069A62"},
    "macAddress": {"settable": false, "value": "02:00:00:00:00:02"}},
   {"embeddedId": "1", "managementPointType": "climateControl", "managementPointSubType": "mainZone",
    "onOffMode": {"settable": true, "values": ["on", "off"], "value": "on"},
    "operationMode": {"settable": true, "values": ["heating", "cooling", "auto"], "value": "heating"},
    "temperatureControl": {"ref": "#temperatureControl", "settable": true, "value": {"operationModes": {
      "heating": {"setpoints": {"roomTemperature": {"settable": true, "value": 21, "minValue": 12, "maxValue": 30, "stepValue": 0.5}}}}}}},
   {"embeddedId": "2", "managementPointType": "domesticHotWaterTank",
    "onOffMode": {"settable": true, "values": ["on", "off"], "value": "on"}}],
 "id": "00000000-0000-4000-8000-000000000003"}
```

And the main point of an air purifier, in the shape of an MC80Z:

```json
{"embeddedId": "climateControl", "managementPointType": "climateControl",
 "name": {"settable": false, "maxLength": 20, "value": ""},
 "onOffMode": {"settable": true, "values": ["on", "off"], "value": "on"},
 "airPurificationMode": {"settable": true, "value": "manualFan",
   "values": ["manualFan", "autoFan", "econo", "antiPollen", "circulator", "auto", "moist"]},
 "fanControl": {"ref": "#fanControl", "settable": true, "value": {"airPurificationModes": {
   "manualFan": {"fanSpeed": {"currentMode": {"settable": false, "value": "fixed", "values": ["fixed"]},
     "modes": {"fixed": {"settable": true, "value": 2, "minValue": 1, "maxValue": 4, "stepValue": 1}}}},
   "autoFan": {"fanSpeed": {"currentMode": {"settable": false, "value": "auto", "values": ["auto"]}}}}}},
 "sensoryData": {"ref": "#sensoryData", "settable": false, "value": {
   "roomTemperature": {"value": 21, "unit": "°C"}, "roomHumidity": {"value": 56, "unit": "%"},
   "pm1Concentration": {"value": 1, "unit": "µg/m³"}, "pm25Concentration": {"value": 2, "unit": "µg/m³"},
   "pm10Concentration": {"value": 2, "unit": "µg/m³"}}}}
```

### Reading the list

- **Everything is optional.** A characteristic is an object with `value`; around it may be `settable`, `values`, `minValue`, `maxValue`, `stepValue`, `unit`, `maxLength`, `ref` and `name`. What is missing is not offered; an unknown word is ignored.
- **The order of keys isn't fixed.** In most answers `id` comes after `managementPoints`, in some before it (seen). A unit is read when its object is complete. `_id` repeats `id` and is deprecated; it is read when `id` is missing.
- **`embeddedId` isn't a name to rely on.** Air conditioners have `climateControl`, others digits. The point is found by `managementPointType`, and its `embeddedId` kept for the commands.
- **Size.** 5 to 9 KB for a unit, up to 11 KB with full schedules, all in one array; ten units may be 100 KB. These are answers to the developer portal's tokens, and the app's get more (H #725), so they are lower bounds. The bridge cuts the array into its objects while it arrives and parses one at a time, so memory holds one unit's text, not the list. An object over 96 KB is left out, with its size in the log. `schedule`, `blockScheduleV2`, `consumptionData` and `outputData`, together more than half of it, aren't read.
- **`isCloudConnectionUp` false** means that Daikin's cloud has lost the adapter. The unit counts as not answering, and its last state stays. Everything may be `"settable": false` then.
- **A unit missing from the list** gets an error ("No longer on this Onecta account"). Nothing is removed by itself.
- `ssid` and `wifiConnectionSSID` hold the person's network name, `ipAddress` and `macAddress` their devices': none goes into the log in full.

### Families

| `deviceModel` | Gateway seen | What | In the bridge |
|---|---|---|---|
| `dx4` | BRP069C4x | Room air conditioners with the built-in adapter | `climate` |
| `dx4` | BRP069C5x | VRV indoor units (FXSA, FXAA). Modes by what the system allows, three fan levels, no `auto` | `climate` |
| `dx23` | BRP069C8x | Sky Air: cassettes, ducted units (FBA). Three fan levels, no louvers | `climate` |
| `dx23` | BRP069A4x, A8x, B4x | Older adapters | `climate`, unless the `daikin` integration has them on the home network |
| `air-purifier` | BRP069C4x | MC80Z (seen), MCK70Z (in Daikin's examples) | `air_purifier` |
| `Altherma`, `altherma4`, `NDJ` | BRP069A6x, A78 and others | Heat pumps, hot water tanks, gas boilers | Listed as unsupported |
| `homehub`, `home-control` | | Hubs | Not listed: no function of their own |

What decides isn't `deviceModel` but the points: an `airPurificationMode` makes an air purifier; an `operationMode` with a `roomTemperature` target makes an air conditioner, unless `deviceModel` begins with `altherma` (in any case of letters) or there is a point `domesticHotWaterTank`, `domesticHotWaterFlowThrough` or `indoorUnitHydro`.

The unit's name is the main point's `name`, or the indoor unit's `modelInfo` when it is empty, as it is on some units. Its model is the indoor unit's `modelInfo`, else the gateway's; its firmware is the gateway's `firmwareVersion` with dots.

### Mapping for air conditioners

| Onecta | kb_core |
|---|---|
| `onOffMode` `on`, `off` | `power` |
| `operationMode` `auto`, `cooling`, `heating`, `dry`, `fanOnly` | `KB_MODE_AUTO`, `_COOL`, `_HEAT`, `_DRY`, `_FAN`; `modes` from `values` |
| `operationMode` `humidification` | Shown as dry, never offered (Ururu Sarara) |
| `temperatureControl` … `{mode}/setpoints/roomTemperature` | `setpoint[mode]`. `dry` and `fanOnly` have none, and some systems have none in `auto`. `auto` has one target, not two |
| `minValue`, `maxValue`, `stepValue` of the targets | `setpoint_min` and `_max` are the widest of all modes; a command is brought into its own mode's range. The step is 0.5, or 1 when the unit says so; steps of 0.1 (BRP069C5x) become 0.5 |
| `fanControl` … `{mode}/fanSpeed/currentMode` | `auto` is `KB_FAN_AUTO`, `quiet` `KB_FAN_QUIET`, `fixed` the level in `modes/fixed` |
| `modes/fixed` `minValue`, `maxValue` | `fan_levels`, usually 5 or 3 |
| `fanDirection/vertical`, `/horizontal` `currentMode` | `swing_v`, `swing_h`. `swing` is on; `stop` and `fixed` are off. `windNice` (comfort airflow, floor heating) shows as off |
| `powerfulMode`, `econoMode`, `streamerMode` `on`, `off` | `KB_FEAT_POWERFUL`, `_ECONO`, `_STREAMER`, for those that are there and can be set |
| `sensoryData/roomTemperature`, `/outdoorTemperature`, `/roomHumidity` | `room_temp`, `outdoor_temp`, `humidity` |

- **The fan and the louvers belong to a mode.** The state shown is the current mode's. The capabilities are those of all modes together, since the home apps build an accessory from them, which mustn't change with every mode: in `dry` the fan usually offers `auto` only, and some units have no fan entry for it at all. A setting the mode doesn't have isn't sent; the log says so and the page shows the real one again.
- **An outdoor temperature above 127 °C is a negative one.** BRP069C4x with firmware 2_6_2 answers 251 for −5 °C while stating a range of −9 to 39: the byte's sign is lost (seen, H #879, with six days of readings and the local weather beside them). From 128 to 255, 256 is subtracted; when the result is outside −50 to 60, the reading is dropped. The same goes for the room temperature.
- **Holiday mode** (`isHolidayModeActive`) blocks commands until it ends or the person ends it in the app. The bridge logs it once and leaves it.

### Mapping for air purifiers

| Onecta | kb_core |
|---|---|
| `onOffMode` | `power` |
| `airPurificationMode` | `mode`, with the words of `values` in their order as `mode_names`: `manualFan` "Manual", `autoFan` "Auto Fan", `econo` "Econo", `antiPollen` "Anti-Pollen", `circulator` "Circulator", `auto` "Auto", `moist` "Moist" |
| `fanControl/airPurificationModes/manualFan/fanSpeed/modes/fixed` | `fan_levels`, usually 4; the level when the mode is `manualFan` |
| Every other mode | `KB_FAN_AUTO` |
| `sensoryData` `pm25Concentration`, `pm10Concentration`, `roomHumidity`, `roomTemperature` | `pm25`, `pm10`, `humidity`, `room_temp` |

`pm1Concentration` and `processedSensoryData` (levels from 1 to 5 or 6) have no place in kb_core. Neither has `humidityControl` (off, low, medium, high) of the models with a humidifier: it isn't shown or changed.

## Commands

Each is a `PATCH` on a characteristic of the main point. A plain characteristic takes `{"value": …}`; one with a tree takes the place in it as well:

| Change | Characteristic | Body |
|---|---|---|
| Power | `onOffMode` | `{"value":"on"}` |
| Mode | `operationMode` | `{"value":"heating"}` |
| Target | `temperatureControl` | `{"path":"/operationModes/heating/setpoints/roomTemperature","value":21.5}` |
| Fan automatic, quiet | `fanControl` | `{"path":"/operationModes/cooling/fanSpeed/currentMode","value":"auto"}` |
| Fan level | `fanControl` | First `…/fanSpeed/currentMode` to `"fixed"`, then `{"path":"/operationModes/cooling/fanSpeed/modes/fixed","value":3}` |
| Louver | `fanControl` | `{"path":"/operationModes/cooling/fanDirection/vertical/currentMode","value":"swing"}` |
| Special mode | `powerfulMode`, `econoMode`, `streamerMode` | `{"value":"on"}` |
| Purifier's mode | `airPurificationMode` | `{"value":"autoFan"}` |
| Purifier's fan level | `fanControl` | First the mode `manualFan`, then `{"path":"/airPurificationModes/manualFan/fanSpeed/modes/fixed","value":2}` |

- **One request changes one thing**, so turning a unit on in another mode with a target takes three. They go out in the order power on, mode, target, fan, louvers, special modes; power off goes alone. H does it in this order, since a unit that is off may not let its mode be set. A step whose value the unit already has is left out, but only when the list is less than half a minute old: on an older one the remote may have changed it since, and then everything that was asked for goes out.
- **The mode in the path** is the one the unit is in after the change.
- **Only what the list offered**: a value outside `values` or the range, or a path that isn't there, is never sent; the service would answer 400 or 422. A fan level when `values` has only `fixed` needs no first step.
- **One at a time per unit**, 400 ms apart (read, M). Different units may overlap.
- **`settable` false** isn't a reason to hold a command back: it can be out of date when the unit was just turned on. The service decides.
- **When a step fails**, the rest isn't sent and the list is read again.
- Louver off is `stop`, or `fixed` when `stop` isn't among the values.

### After a command

204 says that the cloud took it, not that the unit did. The list may show the old value for a while: one person measured 2.5 to 3 minutes with the developer portal's tokens, with a jump back in between (seen, H #366). The Onecta app itself lagged too. M reads again after 60 seconds, H lets no read through for 30.

Every value a command changed stays as sent until a list read later agrees, or until three minutes have passed; then the list has the last word. The list is read 20 seconds after the last command, again after 60, and once more when the three minutes are over if it still disagrees.

## Not used

### Push

`wss://wsapi.onecta.daikineurope.com` with `Authorization: Bearer {access token}` in the handshake sends changes as they happen. Two clients are built on it (read, M, R), with the app's tokens; the developer portal's aren't accepted (read, M). It would keep one of the bridge's TLS connections for good, and what it adds is changes from the remote within seconds instead of minutes. It is the first thing to add once the rest has proved itself.

- Nothing is sent to subscribe. The client pings every 30 seconds.
- The connection ends every two hours or so (seen, M #6), so it is opened again with the token then valid. Waiting between tries: 1 s, doubled, up to 5 minutes, with some chance in it, and counted anew after a minute of quiet service.
- Messages are JSON texts:

```json
{"event": "gateway:managementpoint:characteristic", "eventType": "update",
 "gatewayDeviceId": "00000000-0000-4000-8000-000000000001", "embeddedId": "climateControl",
 "managementPointId": "00000000-0000-4000-8000-000000000002", "type": "climateControl",
 "data": {"name": "sensoryData", "settable": false, "value": {
   "roomTemperature": {"value": 26}, "outdoorTemperature": {"value": 31.5}}}}
```

- `{"event": "group:characteristic", …}` with `groupId` and `siteId` names no unit: read the list again. `{"message": "Internal server error", …}` is to be ignored.
- The sources disagree on `value`: the whole characteristic (R), or only the part that changed (M). Merging objects key by key and replacing everything else covers both.

### Energy

`consumptionData/value/electrical/{heating|cooling}` has `d` (24 numbers: two-hour blocks of yesterday and today), `w` (14 days: last week and this one, from Monday) and `m` (24 months: last year and this one), in kWh, `null` for what isn't known yet, brought up to date about every two hours (documented). They are windows that move at midnight, on Mondays and at New Year, not a meter, mostly in whole kWh. On the main point they are the indoor unit's share (read, R); on the point `outdoorUnit` they belong to an outdoor unit that several may share. `caps.energy` promises a unit's own meter, so energy is left out for now. If it is added: today is `d[12]` to `d[23]`, and the sum of `m[12]` to `m[23]` over all modes grows through the year and starts again on January 1st, which `kb_unit_set_energy` allows.

### Other ways to sign in

**In the person's own browser.** The app itself starts at `https://idp.onecta.daikineurope.com/v1/oidc/authorize` with another client ID than the one above (read, R, from the Android app 3.50.1). The person would sign in there, on Daikin's page, and paste the address they are sent to, which begins with `daikinunified://`, into the bridge, which then does step 5. That needs no password on the bridge, and it survives CAPTCHA, two-step verification and accounts of Google or Apple. Against it: the address opens nothing, browsers differ in whether they show it, a phone with the app installed is likely to open the app with it (inferred), and it needs a secret that belongs to that client ID. It is the way out if the sign-in above stops working.

**The developer portal.** Everybody registers an application of their own at Daikin, with a client secret and an https address to be sent back to, and has 200 requests a day and no push. That is a lot to ask, and the day's requests run out.

**Never sent:** firmware updates (`PUT …/firmware/…`), holiday mode, schedules (`PUT …/schedule/…`), names, `accounts.register` or any other change to the account, `/v1/oidc/revoke`, and anything for heat pumps and hot water tanks.

## Not verified

- The whole sign-in, and whether it works without `riskContext`.
- The lifetime of both tokens with the app's identifiers, whether the refresh token changes with each renewal there too, and whether an old one is taken again for a few seconds.
- The day's limit, and whether the app on the phone draws on the same one.
- The size of the list with the app's tokens, the length of `login_token` and the tokens. (`context` had 866 characters on 2026-12-27.)
- Every command. The bodies are Daikin's own examples; the answers to the purifiers' weren't seen by anyone.
- How long the list lags.
- BRP069C5x: that `dry` without a fan entry is all there is to it.
- How long Daikin leaves this sign-in as it is. In July 2024 it withdrew the identifiers other clients used, and all of them stopped on one day.

## What testers should report

1. The indoor unit's model, and the adapter and its firmware from the unit's page.
2. Whether the sign-in worked. If not, the log's lines with `onecta`: they name the step and the service's code.
3. The line with the day's limit after the first list.
4. For each mode: whether power, target, fan and louvers do what was asked, and after how many seconds the unit itself reacts.
5. Whether the bridge is still signed in after a day, after a week, and after a power cut, and whether the log says "signing in again with the stored account" in between.
6. In winter: whether the outdoor temperature is right below 0 °C.

## Test vectors

Made up, except the first line, which is RFC 7636's.

| Input | Expected |
|---|---|
| PKCE verifier `dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk` | Challenge `E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM` |
| Client `example-client`, secret `example-secret` | `Authorization: Basic ZXhhbXBsZS1jbGllbnQ6ZXhhbXBsZS1zZWNyZXQ=` |
| `Location: https://id.daikin.eu/cdc/onecta/oidc/proxy.html?context=ab%2Bcd%3D%3D&mode=login` | Context `ab+cd==` |
| `Location: daikinunified://cdc/?code=st2.abc%2Fdef&state=0011` | Code `st2.abc/def` |
| `Location: daikinunified://cdc/?error=access_denied&error_description=no%20consent` | Refused, "no consent" |
| Login `{"errorCode":0,"sessionInfo":{"login_token":"st2.x"}}` | Login token `st2.x` |
| Login `{"errorCode":0,"UID":"1"}` | Unexpected answer, not a wrong password |
| Login `{"errorCode":206001,"regToken":"r","sessionInfo":{"login_token":"st2.x"}}` | `KB_ACCOUNT_TERMS` |
| Token 200 without `refresh_token` on a renewal | The old refresh token stays |
| Token 400 `{"error":"invalid_grant"}` | The session ends |
| Token 403 `{"error":"invalid_client"}` | The identifiers are refused; the tokens stay |
| Token 403 with an HTML page | The tokens stay |
| The first example above, in pieces of 1, 7 and 1,460 bytes | One `climate` unit `onecta:020000000001`, on, cooling, target 25.5, range 10 to 33, step 0.5, level 3 of 5, `swing_v` on, `swing_h` off, room 26, outdoor 31.5 |
| The same with `id` before `managementPoints`, and with every object's keys reversed | The same unit |
| The same with `"operationMode"` `dry` | Fan automatic, louvers off, no target; the same capabilities as in `cooling` |
| `outdoorTemperature` 251 | −5 |
| `outdoorTemperature` 130 | None (−126 is impossible) |
| `stepValue` 0.1 | Step 0.5 |
| Target 35 in `heating` with `maxValue` 31 | 31 is sent |
| Off, `cooling` to on, `heating`, 22 | Three requests: `onOffMode` "on"; `operationMode` "heating"; `temperatureControl` 22 at `/operationModes/heating/setpoints/roomTemperature` |
| Fan `auto` to level 2 in `cooling` | `…/currentMode` "fixed", then `…/modes/fixed` 2 |
| Fan level 3 to level 2 in `cooling` | One request, `…/modes/fixed` 2 |
| Purifier in `econo` to level 4 | `airPurificationMode` "manualFan", then `…/manualFan/fanSpeed/modes/fixed` 4 |
| The heat pump above | Listed as unsupported, `onecta:020000000002` |
| The same with `deviceModel` missing | Listed as unsupported, for its hot water tank |
| `[]` | No units, not an error |
