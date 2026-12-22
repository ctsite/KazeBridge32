# Panasonic Comfort Cloud protocol

Panasonic air conditioners sold in Europe, Oceania and much of Asia, among others, are set up in the **Panasonic Comfort Cloud** app. It has nothing in common with the Taiwanese Panasonic app but the maker: another account, another service, other codes (that one is [panasonic-protocols.md](panasonic-protocols.md)). No way of controlling these units on the local network is known, so everything here goes through Panasonic's cloud.

This page is the spec of the `comfortcloud` integration (`components/kb_int_comfortcloud`). It was written from open-source clients and public reports. **Nothing on it has been tried against an account or a unit yet**: the sign-in and the session have only run against stand-ins, and all that was ever sent to Panasonic is a bare TLS handshake to each host. Reports from people with these units help (see [What testers should report](#what-testers-should-report)).

Marking used below: a fact without a mark was **read** from a client's code or a report; **inferred** = concluded from what was read; **unknown** = needs an account or a unit.

## References

| Short name | What it is |
|---|---|
| The library | [aio-panasonic-comfort-cloud](https://github.com/sockless-coding/aio-panasonic-comfort-cloud), the client behind the Home Assistant integration |
| The HA integration | [panasonic_cc](https://github.com/sockless-coding/panasonic_cc), for Home Assistant; its issues are the best record of how the service behaves (`#n` below) |
| The Homebridge plugin | [homebridge-panasonic-ac-platform](https://www.npmjs.com/package/homebridge-panasonic-ac-platform), partly based on older versions of the library |
| Guardian's client | [auth0-guardian.js](https://github.com/auth0/auth0-guardian.js), Auth0's public client for its second-factor service, which Panasonic's page uses |

The bridge implements the protocol from this description and copies no code. IDs, serial numbers and tokens in the examples are made up.

## In the bridge

| | |
|---|---|
| Integration id | `comfortcloud` |
| Brand | Panasonic Comfort Cloud |
| Protocol shown | Comfort Cloud |
| Account | The Panasonic ID of the app: email and password, and a code when the service wants one. The password is used once and never stored; the bridge runs on the tokens the sign-in hands out |
| Bridges | Full only (TLS) |
| Unit ID | `comfortcloud:` and the first 32 hex digits of the SHA-256 of the device's GUID. A GUID carries a serial number and characters an ID can't have; the unit's `cfg` keeps it as it came (`guid`, with the device `type`) |
| Kind | `climate`. Heat pumps, hot-water units and anything else on the account are listed as unsupported |
| `keeps_tls` | false: there is no push channel, so no connection is kept |
| Not offered | Energy figures, zones, nanoe on its own, clothes drying, +8 °C heating, inside cleaning, iAUTO-X, timers |

## Hosts

| Host | Role |
|---|---|
| `authglb.digital.panasonic.com` | Sign-in and tokens: an Auth0 tenant, `pdpauthglb-a1` |
| Named by the second-factor page (`serviceUrl`) | Auth0 Guardian's API. Its host is unknown |
| `accsmart.panasonic.com` | The app's API |
| `itunes.apple.com` | Only to look up the app's version, as the bridge itself and with nothing of the account |

**Who may receive a secret.** Passwords, codes, tokens and cookies go only to HTTPS addresses whose host is `panasonic.com` or `auth0.com` or under one of them, without a port or user name. Every redirect and every address taken from a page is checked before anything is sent there; any other ends the sign-in. Certificates are always verified.

### Certificates

ESP-IDF's common bundle holds DigiCert Global Root G2, where the sign-in hosts' chains end, but not the root of the API's: **SECOM Security Communication RootCA2**. The build adds that one and its successor, SECOM TLS RSA Root CA 2024 (`config/certs/extra_roots.pem`).

**The API's certificate ends on 2027-03-08**, and Mozilla plans to stop trusting RootCA2 for websites on 2027-04-15, so the chain changes before then. What to is unknown: SECOM's new root, or DigiCert as on the sign-in hosts. Both are in the bundle. Check the chain again in February 2027; a third choice would need new firmware.

All three hosts speak TLS 1.2 with ECDHE-RSA and AES-GCM, and RSA signatures with SHA-256 (2026-12-22).

## Sign-in

An OAuth 2 authorization-code flow with PKCE, driven by making the requests of the hosted sign-in page itself. Client ID, redirect URI and the rest are built into the app and are in `cc_auth.h`. One cookie jar per host serves the whole sign-in, and redirects are followed by hand.

| # | Request | Answer |
|---|---|---|
| 1 | `GET /authorize?…` with the PKCE challenge, scope, audience and redirect URI | 302 to `/login?state=…` |
| 2 | `GET` that page | 200, and the cookie `_csrf`. The page itself is read past, not kept |
| 3 | `POST /usernamepassword/login`, JSON: user name, password, the `_csrf` cookie's value, the `state` of step 2's address, tenant and connection | 200 with a page: a form of hidden inputs, or a [second factor](#second-factor). 4xx: refused |
| 4 | `POST /login/callback` with every hidden input of that page as a form | 302 |
| 5 | `GET` the redirects, at most eight, each to a trusted host | 302 to the app's redirect URI with `code`, or a second-factor page |
| 6 | `POST /oauth/token`, JSON: the code and the PKCE verifier | `access_token`, `refresh_token`, `expires_in`, `scope` |
| 7 | `POST /auth/v2/login` on the API with `{"language":0}` | `clientId`, which every later API request carries |
| 8 | `GET /device/group` | The device list, or 4103: [new terms](#terms) |

- Steps 1, 3 and 6 are the app's own requests (user agent `okhttp/4.10.0`, header `Auth0-Client`), 2, 4 and 5 those of its web view, with a mobile browser's user agent, and 7 and 8 [API requests](#api-requests).
- The library posts the `_csrf` cookie with its attributes instead of its value and still signs in, so the field is evidently not checked strictly (inferred). The bridge sends the value.
- Step 8 isn't part of the app's sign-in. The bridge makes it there because terms only show in it, and the person is still at the page to be told.
- The whole sign-in has 40 s, so a service that takes more than about 4 s for each answer can't be signed in to. No request is repeated: a second password try would count as one.

**Refusals of step 3.** A `code` starting with `invalid_user` is a wrong email or password. HTTP 429, `too_many_attempts` or a blocked user mean that the service takes no more tries for now, whatever the password: the bridge says so, and sends no sign-in for 15 minutes, since failed tries kept a block going for another day (#144).

### Second factor

Panasonic asks for two-factor authentication on every account. Whether a sign-in like this one is then asked for a code differs, and the reports disagree: always with an authenticator app, "rarely", never, or never for accounts on text messages; some of those were asked for a code that didn't come (#506), others got theirs (#510). So the bridge takes each of the three: no code, one from an authenticator app, one by text message. The page is told which (`KB_ACCOUNT_CODE_APP`, `KB_ACCOUNT_CODE_SMS`).

Two kinds of page ask for a code, after step 3 or step 5:

- **Auth0's classic one**, known by a hidden input `mfa_token`. `POST /oauth/token` with grant type `http://auth0.com/oauth/grant-type/mfa-otp`, that token and the code (`otp`) gives the tokens directly. Authenticator apps only.
- **Guardian's**, known by a script object `window.__g_config`. It is JavaScript, not JSON; the bridge reads the strings `requestToken`, `serviceUrl` and `postActionURL` from it. Then, at `serviceUrl`:

| # | Request | Answer |
|---|---|---|
| 1 | `POST /api/start-flow`, bearer `requestToken`, `{"state_transport":"polling"}` | `transactionToken`, and what the account is set up with |
| 2 | Text messages only: `POST /api/send-sms`, bearer `transactionToken`, no body | The service sends the code |
| 3 | `POST /api/verify-otp`, `{"type":"manual_input","code":"…"}` | 2xx; 403 for a wrong code |
| 4 | `POST /api/transaction-state`, no body | `state`: `accepted` with the signature in `token`, `rejected`, or not decided yet (asked again after 2 s, five times at most) |
| 5 | `POST` the form `accepted=true&signature=…` to `postActionURL` | 302, and on with step 5 of the sign-in |

- Neither client sends request 2. Guardian's own client does, which may be why the code never came in #506 (inferred). A refusal of it doesn't stop the sign-in, since the service may text by itself.
- An account set up with both is asked for the app's code.
- An account whose second factor was never set up can't finish here: the bridge points to the app.
- The sign-in waits for its code for ten minutes, in memory only: cookies and tokens of the half-finished sign-in, never the password. A code continues that sign-in; it never starts another. Five wrong codes end it. After a restart of the bridge the person begins again.

The log names the account's methods as the service does (`second factor of the account: …`), and the status and length of each answer; never an address with its query, a body or a header.

### Tokens

| | |
|---|---|
| Access token | A JWT, valid for 24 hours |
| Refresh token | Its lifetime is unknown; clients have run for weeks on one sign-in. **Each renewal returns a new one** (#509) |
| An old refresh token | Refused with 403 `invalid_grant`. By Auth0's usual rule, using one again also ends the newer one (inferred) |

Renewal is `POST /oauth/token` with grant type `refresh_token` and the scope of the last answer. Losing the new token means a new sign-in by the person, code included, so:

- Only the session's one task renews, an hour before the end, on a new connection, so that nothing underneath repeats the request.
- The new refresh token is stored before the new access token is used.
- When the answer is lost or can't be read, the bridge asks once more within ten seconds, while the service is most likely to take the old token again (Auth0 has a setting for that; Panasonic's is unknown).
- Every other failure keeps the tokens. The next try comes after two minutes, or ten when the service refused; the access token still has its hour.
- Only `invalid_grant` ends the session. The tokens are erased, the account shows its error, and nothing is sent until the person signs in again. Units that failed meanwhile are then read at once, from the cache.
- An API request refused with 401 renews the token once and is repeated once, at most once an hour. If the service still refuses, the bridge waits an hour and keeps the tokens.

The access token is stored with the rest, so a restart costs no renewal, except when the token document would grow past 3.5 KB.

**Signing out** forgets everything on the bridge and sends nothing. Whether the app and a client can use one account side by side is unknown for the present sign-in; both clients recommend a second account, with which the units are shared in the app (iOS app 2.2.0 or later).

## API requests

Every request to `accsmart.panasonic.com` carries `Accept`, `Content-Type: application/json`, `User-Agent: G-RAC` and:

| Header | Value |
|---|---|
| `X-App-Name`, `X-App-Type` | `Comfort Cloud`, `1` |
| `X-App-Timestamp` | `YYYY-MM-DD HH:MM:SS`, in UTC. The library sends local time, so the service doesn't compare it closely (inferred). The bridge sends nothing before its clock is set |
| `X-App-Version` | The app's version, below |
| `X-Cfc-Api-Key` | A key made from the time and the token, below |
| `X-User-Authorization-V2` | `Bearer <access token>` |
| `X-Client-Id` | `clientId`; left out in the request that asks for it |

**The key.** `SHA-256("Comfort Cloud" + salt + ms + "Bearer " + token)` in hex, where `ms` is the header's time in milliseconds, with `cfc` inserted after the ninth digit. The app fetches salt and insert, encrypted, since version 5; what it gets is still what older versions had built in, so the bridge has them built in too. If Panasonic ever changes them, every request will fail and new firmware is needed. Test vectors, computed separately:

| Time | Access token | Key |
|---|---|---|
| `2026-01-02 03:04:05` | `test-access-token` | `1772a62c0cfc72d6e1bdc1079275447b9771e4b7a68e79be71553c7375b9abaa6e2` |
| `2026-12-31 23:59:59` | `a.b.c` | `a189a5ad7cfcdde7827bbd89c8b20079d3744f08ab91fb5ddb9be9c9d31cc9c167b` |

**The version.** The service refuses one it takes for too old with 401 and code 4106. The bridge states the version it was built with (`CC_APP_VERSION`). On a 4106 it looks the present one up in the App Store (`https://itunes.apple.com/lookup?id=1348640525`, at most every six hours), states that from then on, also after a restart, and repeats the request once. If that isn't accepted either, the account shows that the bridge needs newer firmware.

### Errors

The API answers with an HTTP status and `{"code":n,"message":"…"}`:

| HTTP | Code | Meaning | The bridge |
|---|---|---|---|
| 401 | 4106 | The stated app version is too old | Looks it up, repeats once |
| any | 4103 | New terms | [Below](#terms) |
| 401 | other | The token isn't accepted | Renews, repeats once |
| 403, 404 | with a code, 4300 for one | Not this account's to read or control | An error of that unit only. Refused commands are reported as not possible, and don't count against the unit |
| 403, 404 | none | The gateway knows no such path | The other way to write the [GUID](#guids-in-paths) |
| 429 | 42901 | Too many requests | Pauses, [below](#limits) |
| 500 | 5005 | The service can't reach the unit | Reads what the service last heard |
| other | | Trouble at the service | Tries again later, less and less often |

### Terms

When Panasonic updates its terms, the sign-in still works but the device list answers 4103. There are requests to accept them. The bridge never sends them: that is the person's to do, in the app. It says so (`KB_ACCOUNT_TERMS`, or the account's error) and looks again after an hour.

## Devices

`GET /device/group` gives the whole account in one reply, about 600 bytes a unit:

```json
{"groupCount":1,"groupList":[{"groupId":1000001,"groupName":"House","deviceList":[
 {"deviceGuid":"CS-AB12CDE+E000000001","deviceType":"3","deviceName":"Bedroom","permission":3,
  "temperatureUnit":0,"autoMode":true,"deviceModuleNumber":"CS-AB12CDE",
  "parameters":{"operate":0,"operationMode":0,"temperatureSet":25,"fanSpeed":0,"fanAutoMode":0,
   "airSwingLR":2,"airSwingUD":2,"ecoFunctionData":1,"ecoMode":0,"ecoNavi":0,"nanoe":1,"iAuto":0}}]}]}
```

- A group may call its list `deviceIdList`.
- `parameters` has no temperatures here, and the unit's modes are missing except `autoMode`: those come with the status. How fresh it is, is unknown.
- `deviceType` `2` is an Aquarea heat pump, `11` a hot-water heat pump, and `dhwFlg` marks hot water too. `4`, `5`, `6`, `8`, `9` and `10` are ducted and commercial air conditioners, called ducted below. `3` and the rest are room units.

### GUIDs in paths

A GUID may hold `+`, `/` and `#`, and is percent-encoded in a path. For `/` the clients disagree: the library writes the letter `f` instead, presumably as the app does, while a report on the Homebridge plugin has `%2F`. The bridge sends the first and, when the gateway knows no such path, the second, which it then keeps for that unit. In JSON bodies the GUID goes unchanged.

## Status

| Request | What it gives |
|---|---|
| `GET /deviceStatus/now/<guid>` | What the service last heard. How old that can be is unknown; the plugin's author found it updated "only from time to time" |
| `GET /deviceStatus/<guid>` | The service asks the unit now. Fails with 5005 when it can't reach it, and did for reachable units when several such requests ran at once (#269) |

```json
{"timestamp":1767323045000,"autoMode":false,"heatMode":false,"fanMode":false,"dryMode":true,"coolMode":true,
 "ecoNavi":false,"powerfulMode":false,"quietMode":true,"airSwingLR":true,"nanoe":true,"ecoFunction":1,
 "parameters":{"operate":0,"operationMode":2,"temperatureSet":23,"fanSpeed":0,"fanAutoMode":0,"airSwingLR":2,
  "airSwingUD":2,"ecoMode":0,"ecoNavi":0,"ecoFunctionData":1,"nanoe":4,"iAuto":1,"airDirection":0,
  "insideTemperature":28,"outTemperature":126}}
```

| `parameters` | Values |
|---|---|
| `operate` | 0 off, 1 on |
| `operationMode` | 0 auto, 1 dry, 2 cool, 3 heat, 4 fan; 6 clothes drying. nanoe on its own reads as 4 with `lastSettingMode` 2 |
| `temperatureSet` | °C, in steps of 0.5 |
| `insideTemperature`, `outTemperature` | °C; 126 and more = no reading. Missing on units that have been off for a while, and always on some models |
| `fanSpeed` | 0 automatic, 1 to 5. Keeps its value under Quiet |
| `ecoMode` | 0 normal, 1 Powerful, 2 Quiet |
| `fanAutoMode` | Which louvres move: 0 both, 1 none, 2 the vertical, 3 the horizontal |
| `airSwingUD` | Vertical position: 0 up, 3, 2 middle, 4, 1 down; 5 swinging |
| `airSwingLR` | Horizontal position, 2 middle, 6 none. The clients disagree about which of the others are left and right; the bridge only uses the middle |
| `airDirection` | 1 and 3: no horizontal louvres |
| `nanoe` | 0 none, 1 off, 2, 3 and 4 kinds of on |
| `ecoNavi`, `ecoFunctionData`, `iAuto` | ECONAVI, AI ECO and iAUTO-X: 0 none, 1 off, 2 on |

### Mapping to `kb_kinds`

| `kb_caps_t` / `kb_state_t` | From |
|---|---|
| `power`, `mode` | `operate`, `operationMode`; clothes drying shows as Dry. Automatic mode on a unit without it is iAUTO-X of a cooling-only unit and shows as Cool |
| `modes` | The five flags. Fan only when `fanMode` says so: the HA integration always offers it, but whether a unit with a false flag takes it is unknown |
| `setpoint[]` | `temperatureSet` for every mode but fan; 16 to 30 °C in steps of 0.5, which the service never states |
| `room_temp`, `outdoor_temp` | The two temperatures. A sensor counts as there once it has given a reading, so it doesn't come and go with the unit |
| `fan` | Quiet when `ecoMode` is 2, else `fanSpeed`. Ducted units: `fanSpeedMode` 0 = no speeds, 3 = three (1, 3 and 5), otherwise five |
| `fan_quiet`, Powerful | `quietMode`, `powerfulMode`; never on ducted units |
| `swing_v`, `swing_h` | `fanAutoMode`. Horizontal when `airSwingLR` (the flag) is set and `airDirection` doesn't rule it out (type 7: the flag alone); neither on ducted units, except vertical with `fanDirectionMode` other than 0 and 3 |
| nanoe | `nanoe` 2 and up |
| Econo | AI ECO where the unit has it, else ECONAVI |

## Commands

`POST /deviceStatus/control` with the GUID and only the parameters that change:

```json
{"parameters":{"operationMode":2,"temperatureSet":24.5},"deviceGuid":"CS-AB12CDE+E000000001"}
```

- **A setpoint never carries `operate`.** The library adds it, which turns the unit on.
- **A mode chosen while the unit is off** isn't sent, since that could start it. The bridge keeps it, shows it, and sends it with the next "on".
- **Turning on** also sends the fan speed and Quiet from when the unit last ran: the plugin found that the service forgets both. Powerful doesn't come back.
- **A fan speed** also sends `ecoMode` 0, or Quiet would go on. Quiet is `ecoMode` 2 alone.
- **A new mode** also sends `iAuto` 1 when iAUTO-X is on, or the unit would stay in it.
- **Swing** is one field for both louvres, so a change of one sends the present state of the other with it. A louvre that stops goes to the middle.
- **nanoe on** sends the value it last had while on, else 2.
- An empty `parameters` is refused with 500, so a change with nothing to send isn't sent.

What the cloud shows after a command may be older than the command. For a minute the bridge lays the values it sent over a cached status; a live one counts as it is.

## Limits

The service answers HTTP 429 and can block an account for up to a day, **with the person's phone signed out as well** (#144). No limits are published. What people reported: 22 units polled every five to ten minutes were too many (#369), so were ten every minute (#144) and one command every five seconds (#152). The limit may count by address too (#131).

So the bridge is sparing, and one account is one budget:

- **60 requests an hour**, at most 15 saved up, one at a time and at least a second apart. A person's commands are always sent and paid back by later polls.
- **Each unit is read every 5 minutes**, or every 80 s times the number of units when that is longer (24 units: 32 minutes); while it is off, a third as often, down to every 30 minutes.
- **Reads are cached ones**, and every sixth asks the unit. A read that follows a command, 8 s after it, also asks the unit, as does one a person asks for (Refresh; twice in half a minute is one). When a live read finds no unit, the cached status is used. A unit that has never answered one is then left with ten cached reads before the next try; one that has is asked at every read, and counts as not answering after three misses in a row.
- **After a start** one device list shows the state of every known unit; their first full reads follow 20 s apart.
- **After a 429** nothing is sent for 15 minutes, then 30, 60, 120 and 240 while it goes on: no polls, no commands and no sign-in. Commands fail at once, and the units and the account say why.

Every request runs in one cloud task (10 KB stack, gone after two idle minutes) that holds one TLS slot for each job. A command waits for a request that is running; polls that can't get their turn within 6 s are put off, not failed.

## Never send

- The requests that accept terms (`/auth/v2/agreement/…`).
- Anything that registers, renames, groups, shares or removes a device, or changes the account.
- Timers, zones, nanoe on its own (mode 5), clothes drying (mode 6), `fireplace`, `insideCleaning` or a setpoint below 16 °C (+8 °C heating).
- Anything to the heat pumps' paths (`/hphw/…`, `/remote/v1/…`).
- More than one request at a time.
- A password, code, token, cookie, email, GUID or `clientId` to the log.

## Not verified

- The whole sign-in against the real service, each kind of second factor, and above all whether request 2 brings the text message.
- Renewal, what a lost answer costs, and how long a sign-in lasts.
- Whether the request budget is low enough, and whether the app on the phone stays signed in.
- Every mapping on a real unit; ducted units in particular rest on one client's reading of the app.
- How fresh the cached status and the device list are.
- Whether a unit's setpoint is in °C when the app is set to °F (`temperatureUnit` 1). The bridge takes it as °C.
- What Panasonic would answer to a wrong request key.

## What testers should report

1. How the account's two-factor authentication is set up, whether the bridge asked for a code, and for a text message, whether it came. The log's line `second factor of the account` helps.
2. Whether the units show the right names, modes, fan speeds and louvres, with the log's two lines about each unit (`type … auto … cool …`, `louvres …`); they hold no serial number.
3. After a change with the remote control: how long until the bridge shows it.
4. Whether turning a unit on from the bridge brings back its fan speed and Quiet.
5. Whether a setpoint sent while the unit is off leaves it off.
6. Whether fan mode works from the app on a unit where the bridge doesn't offer it.
7. Whether the app on the phone stayed signed in, with the same account or a second one.
8. Any "Too many requests", with the number of units on the account and what else uses it.
