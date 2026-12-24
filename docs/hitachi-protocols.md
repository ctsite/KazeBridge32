# Hitachi (Taiwan) cloud protocol

Hitachi Taiwan air conditioners registered in the **雲端智慧控** app (airCloud Home in English; not airCloud Go, the app of the other countries, whose cloud is another one: [aircloud-protocols.md](aircloud-protocols.md)) have no known local protocol, so under the local-first rule `kb_int_hitachi` reaches them through the vendor's cloud: AWS Cognito for sign-in, a small HTTPS API for the device list, and AWS IoT Core MQTT over WebSocket for status and commands. Every Hitachi unit is marked as reached through the cloud, so none of them counts for the OTA self-test. If a local path turns up, it takes precedence ([roadmap.md](roadmap.md)).

Behaviour is ported from [homebridge-jci-hitachi-platform](https://github.com/tasict/homebridge-jci-hitachi-platform) (same author, TypeScript): `src/jci-hitachi-connections.ts` (Cognito and the device list), `src/jci-hitachi-aws-api.ts` (session, MQTT, reconnects), `src/jci-hitachi-models.ts` (payloads), `src/jci-hitachi-constants.ts` (backend coordinates) and `src/accessories/climate.ts` (the air conditioner mapping). It runs against the real cloud, so port its behaviour rather than re-deriving it. The **airCloud Go** product line uses a different backend, which `kb_int_aircloud` speaks ([aircloud-protocols.md](aircloud-protocols.md)).

The code is split the same way as the Daikin integration: `src/hitachi_proto.c` and `src/hitachi_sigv4.c` hold everything that can be pure C (request bodies, replies, topics, payloads, the mapping, SigV4) and are host-tested in `test/host/test_hitachi.c`; `src/hitachi_https.c` and `src/hitachi_session.c` hold the transport and the kb_core glue.

## Backend

| What | Value |
|---|---|
| Region | `ap-northeast-1` |
| Cognito user pool | `ap-northeast-1_aTZeaievK`, app client `7kfnjsb66ei1qt5s5gjv6j1lp6` |
| Cognito endpoints | `cognito-idp.ap-northeast-1.amazonaws.com` (user pool), `cognito-identity.ap-northeast-1.amazonaws.com` (identity pool) |
| Device list | `https://iot-api.jci-hitachi-smarthome.com/GetAllDevice` |
| MQTT | `wss://a8kcu267h96in-ats.iot.ap-northeast-1.amazonaws.com/mqtt`, SigV4 service `iotdevicegateway` |

These are the vendor app's public constants. Every host chains to Amazon Root CA 1, which is in ESP-IDF's common certificate bundle; the firmware verifies every connection against the bundle.

## Sign-in

All Cognito calls are `POST /` with `Content-Type: application/x-amz-json-1.1`, `X-Amz-Target: <operation>` and `User-Agent: Dalvik/2.1.0`, as the vendor's clients send them.

1. **`AWSCognitoIdentityProviderService.InitiateAuth`** with `USER_PASSWORD_AUTH` (the password goes in the body over TLS; there is no SRP), or with `REFRESH_TOKEN_AUTH` and a stored refresh token:

   ```json
   {"AuthFlow": "USER_PASSWORD_AUTH", "AuthParameters": {"USERNAME": "<email>", "PASSWORD": "<password>"}, "ClientId": "7kfnjsb66ei1qt5s5gjv6j1lp6"}
   ```

   The reply's `AuthenticationResult` holds `AccessToken`, `IdToken`, `RefreshToken` and `ExpiresIn` (seconds, 3600). A refresh reply has no `RefreshToken`: the old one stays valid. A reply with `ChallengeName` instead (a new password required, MFA) can't be completed by the bridge and counts as a rejected login.
2. **`AWSCognitoIdentityProviderService.GetUser`** with `{"AccessToken": ...}`. Of the `UserAttributes`, two matter:
   - `custom:cognito_identity_id`: this login's identity;
   - `custom:host_identity_id`: the identity that owns the devices. MQTT topics start with it. When the two are equal, this is the **host (owner) account**; otherwise the devices were shared to it.
3. **`AWSCognitoIdentityService.GetCredentialsForIdentity`** on the identity endpoint, with `{"IdentityId": <identity>, "Logins": {"cognito-idp.ap-northeast-1.amazonaws.com/ap-northeast-1_aTZeaievK": <IdToken>}}`. The reply's `Credentials` holds `AccessKeyId`, `SecretKey`, `SessionToken` and `Expiration` (Unix seconds), for signing the MQTT connection.

Errors come back as HTTP 400 with `{"__type": ..., "message": ...}`:

| `__type` | Meaning for the bridge |
|---|---|
| `NotAuthorizedException` | Wrong login, or an expired or revoked refresh token. With the message `Password attempts exceeded` it is a temporary lockout instead |
| `UserNotFoundException`, `UserNotConfirmedException`, `PasswordResetRequiredException` | Rejected login |
| `TooManyRequestsException`, `LimitExceededException`, `TooManyFailedAttemptsException` | Throttled: try later |
| anything else, 5xx | Temporary error |

**Sign-in from the settings** runs one password `InitiateAuth`. A rejected login answers `account_rejected`; anything else is `unreachable`.

**What is stored.** kb_core keeps the email and password in the account document (`a_hitachi`), so the bridge can sign in again by itself. The integration stores only `{"user", "refresh_token"}` in the token document (`t_hitachi`), which the settings backup leaves out. A refresh token stored for another user is ignored. Access and ID tokens live only in RAM: they last an hour and every session start refreshes them.

**Refresh before password.** Every (re)connect first tries `REFRESH_TOKEN_AUTH`, and signs in with the password only when the refresh token is refused, as the reference does: reconnects happen every 30 s to 10 minutes during an outage, and repeated password logins risk throttling or a lockout. When the password itself is refused, the bridge stops trying (proposed, stricter than the reference, which keeps retrying): the account shows an error until someone signs in again, so a changed password can't lock the account.

## Device list

`POST /GetAllDevice` with body `{}`, `Authorization: Bearer <IdToken>` and `Content-Type: application/json`:

```json
{"results": {"Things": [{"ThingName": "...", "CustomDeviceName": "Living room", "DeviceType": "1"}]}}
```

- `DeviceType` arrives as a **string** here and as a number elsewhere; parse both.
- Types: `1` air conditioner, `2` dehumidifier, `3` air purifier. Only air conditioners are supported: the reference recognises the other two but has no payload mapping for them, so discovery lists them as unsupported rows that can't be added, like every device on the account (owner's decision, 2026-12-15).
- `CustomDeviceName` is the name from the vendor app (UTF-8, may be missing).
- At most `CONFIG_KB_INT_HITACHI_MAX_THINGS` devices (16 by default) are read from one account; the rest of the list is dropped. A ThingName that can't be used in a topic (empty, longer than AWS IoT's 128 characters, or containing `/`, `+` or `#`) is skipped, with a warning in the log. A unit opened beyond the limit fails with "Too many Hitachi devices".
- ThingNames have the form `<region>:<identity UUID>_<number>`, about 66 characters. 0.3.0 and earlier skipped any ThingName of 64 characters or more, so such an account showed no devices.
- Unit IDs are `hitachi:<ThingName>`, with `A`–`Z` lowercased. A ThingName longer than 39 characters (so every ThingName of the form above), or with characters other than letters, digits, `.`, `_`, `:` and `-`, gets a hashed ID instead (`x` plus 16 hex digits of a 64-bit FNV-1a of the ThingName), which is just as stable. Because of the lowercasing, two ThingNames that differ only in case would get the same unit ID.
- HTTP 401 or 403 means the ID token is no longer accepted; the next call refreshes it.

## MQTT over WebSocket

**Signing.** The WebSocket URL is presigned with SigV4 in query-string form, as AWS IoT's device SDKs do it:

```
GET /mqtt?X-Amz-Algorithm=AWS4-HMAC-SHA256
  &X-Amz-Credential=<AccessKeyId>%2F<yyyymmdd>%2Fap-northeast-1%2Fiotdevicegateway%2Faws4_request
  &X-Amz-Date=<yyyymmddThhmmssZ>
  &X-Amz-SignedHeaders=host
  &X-Amz-Signature=<signature>
  &X-Amz-Security-Token=<SessionToken, percent-encoded>
```

- The canonical request signs only the `host` header and the SHA-256 of the empty body. There is no `X-Amz-Expires`.
- The session token is **not** signed: it is appended after the signature. This is AWS IoT's own rule, and the usual SigV4 form, which signs it, is refused.
- **Host header (unverified).** ESP-IDF's WebSocket client always sends `Host: <host>:443`, while browsers and AWS's SDKs send the host without the port and sign it that way. AWS checks the signature against the header it receives, so the firmware signs `host:<host>:443` first. When the upgrade is refused with HTTP 403, the next attempt signs the other form. Check which one the real cloud accepts, then drop the fallback.
- The whole upgrade request, path included, has to fit ESP-IDF's WebSocket buffer, `CONFIG_WS_BUFFER_SIZE`. The default 1024 is too small for the session token: the bridge needs `CONFIG_WS_BUFFER_SIZE=4096` with `CONFIG_WS_DYNAMIC_BUFFER=y`, so the buffer is freed once connected. The firmware checks the length before connecting and logs `CONFIG_WS_BUFFER_SIZE ... too small` instead of failing obscurely.
- The URL is signed again for every attempt, from fresh credentials, so esp-mqtt's own reconnect is off: a retry with an old URL never succeeds, which is the hang the reference once had.

**Connection.** MQTT **3.1.1** (the reference uses MQTT 5 through AWS's SDK, but only for features 3.1.1 has too, and AWS IoT accepts both). Client ID `<identity id>_<16 random hex digits>`, as the vendor's clients use; keep-alive 120 s; clean session; QoS 1 for everything. AWS ends SigV4 connections after at most 24 hours, so a drop after a stable connection is normal.

**Topics.** Everything is under the host identity:

| Topic | Direction | Payload |
|---|---|---|
| `<host>/+/+/response` | subscribe | the one subscription |
| `<host>/<ThingName>/status/request` | publish | `{"Timestamp": <unix s>}` |
| `<host>/<ThingName>/registration/request` | publish | `{"Timestamp": <unix s>}` |
| `<host>/<ThingName>/control/request` | publish | one field, below |
| `<host>/<ThingName>/<status\|registration\|control>/response` | receive | the reply |

ThingNames are case-sensitive in topics; keep them as the device list spells them.

After connecting, the bridge asks each unit's `registration` and `status` once. The cloud also pushes `status/response` messages when the unit changes by other means (the IR remote, the vendor app), which is how changes show up within seconds.

**Control.** One field per message, as the reference sends them:

```json
{"Condition": {"ThingName": "<ThingName>", "Index": 0, "Geofencing": {"Arrive": null, "Leave": null}},
 "TaskID": 7, "Timestamp": 1797327000, "FanSpeed": 3}
```

`TaskID` counts up from 0 on each connection. A change with several fields is sent as several messages, power on first and power off last. Each waits up to 5 s for a `control/response` for that thing before the next goes out, so they arrive in order. The reference neither waits for the reply nor compares its `TaskID`, and its content isn't documented, so any control reply after the send counts. A missing reply is tolerated, because the broker has acknowledged the message at QoS 1; a dropped connection fails the command. After a control reply the bridge asks for the status again, as the reference does, and a poll doesn't answer from a status older than the last command.

## Status

`status/response` fields (numbers; a reply may be partial, so fields merge into what is known):

| Field | Values | kb_core |
|---|---|---|
| `Switch` | 0 off, 1 on | `power` |
| `Mode` | 0 cool, 1 dry, 2 fan, 3 auto, 4 heat | `mode` |
| `TemperatureSetting` | °C, whole degrees | one target for every mode: `setpoint[auto/cool/heat]`; outside the unit's range it reads as none |
| `IndoorTemperature` | °C | `room_temp` |
| `IndoorHumidity` | % | `humidity` (0 or over 100 reads as unknown) |
| `PM25` | µg/m³ | `pm25` |
| `FanSpeed` | 0 auto, 1 silent, 2 low, 3 medium, 4 high, 5 rapid, 6 express | the same numbers on kb_core's scale: auto, quiet, levels 1–5 |
| `QuickMode` | 0/1 (快速運轉) | the `powerful` feature, on the host account only (proposed) |
| `CleanNotification` | 0/1: a frost wash (凍結洗淨) is recommended | not mapped |
| `CleanSwitch` | 0/1: frost wash running | not mapped |

`registration/response`: `TemperatureSetting` packs the setpoint range, minimum in the high byte and maximum in the low byte (`0x1020` = 16–32 °C; 16–32 when missing or implausible); `Model` and `FirmwareVersion` go to the unit detail page.

Modes, setpoint and fan are written back with the same field names. Setpoints are whole degrees, clamped to the range. Because there is one target for all modes, a target that a platform sets for another mode than the unit will be in is ignored, except in auto, where HomeKit's two thresholds are this one value.

**Not ported yet:**

- Frost wash (`CleanSwitch`, host account only), the clean notification and the reference's automatic frost wash 5 minutes after power-off: kb_core has no feature or sensor for them.
- `VerticalWindDirectionSwitch` and `HorizontalWindDirectionSetting`, which the reference names but never reads or writes. Swing stays off in the caps until their values are known.
- Dehumidifiers and air purifiers.

## Session behaviour

- **Idle costs nothing.** Nothing is allocated until an account is signed in or a unit opens. An account without units keeps no connection (user's decision, 2026-12-19): the sign-in checks the login, discovery reads the device list over HTTPS on its own, and there is no session task at boot. The task starts when the first Hitachi unit opens, which kb_core does once the network is up; the MQTT connection is open while at least one unit exists, closes a minute after the last one is removed, and the task then ends. A unit's poll that comes while the session is still connecting, as the first one after a start does, waits up to 30 s for it rather than count as a failed poll; once an attempt has failed, polls fail at once until it connects. A session task that doesn't stop within a minute of a sign-out is left to end by itself: it no longer reports the account's state, and takes down only its own MQTT client, never the next session's.
- **Discovery** needs no MQTT: it reads the device list over HTTPS (refreshing the tokens if needed) with its own TLS slot, and reports every device on the account. A list read in the last 30 seconds is reused. Model and firmware appear only for devices that have been connected before.
- **TLS slot (proposed).** The session holds exactly one `kb_core_tls_acquire` slot per connection attempt: its HTTPS calls run one after another inside it, then the permanent connection keeps it until it closes. Discovery and sign-in take a slot of their own for their HTTPS calls.
- **Reconnects.** Failures back off 30 s, doubling to 10 minutes, and never stop; they start over when the bridge itself comes back to its network. A connection that lasted a minute or more and then dropped reconnects at once. A connection that hears nothing for 10 minutes while units exist is treated as dead (the reference's rule). A rejected password stops the retries, as above.
- **Polling.** Every 60 s. A status pushed in the last 20 s answers the poll directly. Otherwise the unit asks for `status` and waits up to 10 s. A lost reply is forgiven while the last status is under 3 minutes old; after that the poll fails, so a unit the cloud no longer hears from shows as not responding. With the session down, every poll fails at once with the session's error.
- **Pushed state** reaches kb_core within a second: a status message wakes the unit's task (`kb_unit_request_poll()`), whose poll answers from the status just received without asking the cloud. Every change to a unit in kb_core happens in the unit's own task.
- **Clock.** SigV4 and the payload timestamps need the wall clock, so the session waits for SNTP before its first request. That also keeps it from failing (and backing off) while the network comes up at boot.

## Memory (proposed, not measured)

The open question in [roadmap.md](roadmap.md) is whether the permanent TLS session fits next to HomeKit or Matter on a classic ESP32 without PSRAM. Estimates while connected:

| Item | Size |
|---|---|
| Session task stack (`CONFIG_KB_INT_HITACHI_SESSION_STACK`) | 8 KB |
| esp-mqtt task stack (`CONFIG_KB_INT_HITACHI_MQTT_STACK`) | 6 KB |
| MQTT buffers (in 1.5 KB, out 1 KB) and QoS 1 outbox (capped at 8 KB, normally a few hundred bytes) | about 3 KB |
| Idle TLS connection with `CONFIG_MBEDTLS_DYNAMIC_BUFFER` | about 5–8 KB |
| Tokens kept in RAM (refresh, ID, access) | about 4 KB |
| Thing table | about 300 B per device |
| **Steady state** | **about 26–31 KB** |

A (re)connect adds about 30–40 KB for a few seconds: one TLS handshake at a time, the HTTPS replies (Cognito replies are a few KB; the device list is capped at 24 KB), the signed URL and the WebSocket upgrade buffer. Unit tasks need 4 KB each, because poll and apply only queue messages. Measure this on a classic ESP32 next to HomeKit and Matter before promising Hitachi support there.

## Fixtures

`test/fixtures/hitachi/` holds synthesized replies built from the reference's types, with made-up tokens, identities and ThingNames. The reference has no captured payloads; replace them with anonymized captures once a real account is available.

## Unverified against the real cloud

- Which signed host form the WebSocket upgrade accepts (`host:443` or `host`).
- That the `GetAllDevice` reply fits 24 KB and the presigned path fits a 4 KB WebSocket buffer.
- Whether every control gets a `control/response` (a missing one costs 5 s per field).
- That `Mode` 1 (dry) and 2 (fan) can be set (the reference only sets auto, cool and heat).
- Whether a unit without a humidity or PM2.5 sensor omits the field or reports 0.
- The ThingName format, and so which unit IDs are hashed, and whether two ThingNames can differ only in case (see [Device list](#device-list)).
