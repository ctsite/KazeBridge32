# Usage statistics

From 1.0.0 a bridge can report, once a day and only after its owner agreed, how many devices of which brands it controls and on which version and board it runs. The reports tell the project which brands and boards to test first (user's request, 2026-12-26).

What visitors of the project's site and owners of a bridge are told is on the [privacy page](https://kazebridge32.ctsite.cc/privacy/). It and this document change together.

## Principles

- **Nothing is sent before somebody chooses Share.** The question is never answered in advance, closing it is no answer, and "Don't Share" is as easy to reach as "Share".
- **What is asked for is what is sent.** The question shows this bridge's own numbers, and **What Is Sent** the whole report as the bridge would send it now.
- **No secret on the bridge.** Google Analytics takes reports from anyone who has its API secret. The bridge has none: it posts to a relay on the project's own host, and only the relay has the secret.
- **Every build asks.** A build of one's own asks the same question and needs the same yes, and its reports say that it isn't an official one (user's decision, 2026-12-26).
- **Asked once per bridge, not per version.** The answer is on the bridge and outlives every change of firmware.
- **A yes is for one address.** A build that reports to another host than the one agreed to sends nothing (user's decision, 2026-12-26).
- **Less important than anything else the bridge does.** No report during an update or its self-test, while memory is short or while every TLS connection is taken.

## Which bridges ask

All of them, official or not, except builds with `KB_USAGE_URL` set to `""` ([custom-builds.md](guide/custom-builds.md#usage-statistics)). There the page shows no question and no switch, and the API has no trace of it.

A report says whether the running image carries the project's signature (`official`). The bridge finds that out once after each start, by reading its own image. Until it knows (a few seconds), `/api/info` says `"usage": {"ready": false}` and the page asks again later.

`KB_USAGE_URL` is where the reports go. Whoever publishes builds for other people changes it to a relay of their own or to `""`, so that their bridges don't report to this project. A fork that puts its own public keys into `config/certs/` would even count as official ([firmware-update.md](firmware-update.md#signing-keys)).

## The choice

Where it is asked and changed is in [settings-page.md](settings-page.md#usage-statistics). It is kept in system records, not in the settings ([architecture.md](architecture.md#settings-kb_settings)):

| Record | Holds |
|---|---|
| `use_share` | `1` or `0`. Missing: not answered |
| `use_seen` | `1` once the question has opened by itself, so that it does so only once |
| `use_host` | The host the yes was given for, such as `kazebridge32.ctsite.cc` |
| `use_id` | The random number the reports carry, two numbers and a dot, such as `1804289383.846930886` |
| `use_at` | When the last `first` or `daily` report was sent |
| `use_fw` | The version in the last report |

- **Turning it on** makes a new number. **Turning it off** deletes the number and the notes about the last report, so a later yes can't be connected with an earlier one.
- **Reports to another address.** When `KB_USAGE_URL` of the running build names another host than `use_host`, sharing is off there: nothing is sent, the API and the switch say so, and nobody is asked. The log notes it once after a start. Whoever wants to share with that host turns the switch on, which makes a new number and replaces the earlier yes. Otherwise the records stay as they are, and a build that reports to the first host goes on where it stopped. The port and the path don't matter.
- **Not in backups.** A backup restored on another bridge must not carry the number there, nor undo a choice made since.
- **Erase All Settings** takes everything away, and the question comes again.
- **Changing the firmware** changes nothing, and nobody is asked again: not after an update or a way back, not with a build of one's own in place of an official one or the other way round, and not after the web installer without its erase. A version before 1.0.0 ignores the records, and a later one finds them. Erasing the flash, which writing a `-factory.bin` does as well, takes every setting away, this one included.

## When

| `report` | When |
|---|---|
| `first` | About 15 seconds after somebody chose Share |
| `daily` | Once a day |
| `update` | Once after the version changed. It goes out besides that day's `daily`. A build of one's own with the same version is no change: the next `daily` tells |

- The first check comes 10 to 20 minutes after a start, at random, so that bridges coming back from a power cut don't all report at once; then one every 15 minutes.
- A day begins at midnight UTC+8, the time zone of the Analytics property, so that a bridge counts once in each of its days. Without a clock, a report goes out after an hour, then every 24 hours.
- A connection that fails is tried again at the next check, three times a day at most. An answer that the report itself is refused (`4xx` but `429`) ends the tries for that day.
- A report needs a free TLS slot and 72 KB of free internal RAM, with 20 KB of it in one piece (`NEED_FREE` and `NEED_BLOCK` in `kb_usage.c`), or it waits. Measured on an ESP32-S3 over 65 connections in a row: the task's stack is 8 KB, half of it never used, and a connection takes 22 KB more, 28 KB at most, all of it given back.
- The log says each time what happened, with the tag `cloud`: `Usage statistics sent (5 devices, 2 brands)`, or why not.

## The report

`POST` to `KB_USAGE_URL`, `Content-Type: application/json`, at most 4 KB:

```json
{
  "schema": 1,
  "report": "daily",
  "id": "1804289383.846930886",
  "firmware": "1.0.0",
  "official": true,
  "build": "esp32s3",
  "channel": "stable",
  "edition": "full",
  "psram": true,
  "platform": "matter",
  "paired": true,
  "mqtt": false,
  "units": 3,
  "groups": [
    {"brand": "daikin", "kind": "climate", "units": 2, "cloud_units": 0},
    {"brand": "panasonic", "kind": "dehumidifier", "units": 1, "cloud_units": 1}
  ]
}
```

| Field | Meaning |
|---|---|
| `schema` | The format's number |
| `report` | `first`, `daily` or `update` |
| `updated_from` | With `update` only: the version in the report before |
| `id` | The random number |
| `firmware` | The version, `1.2.3` or `1.2.3-beta.4`. What a build of one's own adds to it is left out, since it may say whose it is; `0.0.0` when it is no such version |
| `official` | Whether the running image carries the project's signature. The bridge says so itself; the relay can't check it |
| `build`, `channel` | The build, as in a release file's name (a name of one's own from `KB_OTA_BUILD` is reported as the chip), and the update channel |
| `edition`, `psram` | [Full or reduced](architecture.md#full-and-reduced-bridges), and whether there is PSRAM |
| `platform`, `paired` | `homekit`, `matter` or `none`, and whether at least one controller is paired |
| `mqtt` | Whether MQTT is on |
| `units` | How many devices the bridge controls. Those of brands or kinds this version doesn't support don't count |
| `groups` | The same devices by integration and kind, sorted, each pair once; `cloud_units` of them are reached through the maker's cloud |

**What is never in it:** the bridge's name or ID, MAC and IP addresses, the Wi-Fi network, the names, models and serial numbers of devices, account names, and anything somebody typed. A field that isn't in the table is refused by the relay, so adding one takes a new version of the relay, this document and the privacy page first.

`test/fixtures/usage/` holds one report of each shape. The firmware's host test makes exactly these, and the relay's test reads them.

## The relay

`relay/usage/worker.mjs`, a Cloudflare Worker on the project's own host. The bridges' own address there never changes; what is behind it may.

| Request | Answer |
|---|---|
| `POST /usage/v1` with a good report | `204` once Analytics has taken it |
| The same with anything wrong | `400` with `error` and the first bad `field`; `411`, `413`, `415` for the length, the size and the type |
| `GET /usage/v1` | `{"schemas": [1]}`, to see that it runs |
| `POST /usage/test` | As `/usage/v1`, but the events are marked for Analytics' DebugView and enter no report |
| Analytics doesn't answer, or the secrets are missing | `502`, `503`: the bridge tries again |

- It checks every field, adds the country Cloudflare says the request came from, and passes the numbers on. **The bridge's IP address and headers are not passed on**, nothing is logged and nothing is stored.
- The secrets `GA_MEASUREMENT_ID` and `GA_API_SECRET` are set in Cloudflare and are nowhere in this repository, its history or its CI.
- A rate limit in front of it stops floods from one address. Someone who sends made-up reports that look right can still spoil the numbers; the relay keeps the secret and the shape safe, not the truth.
- Cloudflare must never challenge `/usage/`, as with `/firmware/` ([firmware-update.md](firmware-update.md#release-source)).
- **Order of a change:** the relay takes a new schema first, then a firmware sends it. It keeps taking the old ones, since bridges stay on old versions for years.

### In Google Analytics

The number is the `client_id`, so a bridge is a "user". Advertising use is denied in every request.

| Event | For | Parameters |
|---|---|---|
| `bridge_report` | Each `first` and `daily` report | `fw_version`, `release` (stable or beta), `fw_origin` (official or own), `channel`, `build`, `chip`, `edition`, `psram`, `platform`, `paired`, `mqtt`, `units`, `cloud_units`, `unit_count`, `brands`, `brand_count`, `makers`, `maker_count`, `kinds`, `report_type` |
| `unit_group` | Each group in it | `brand`, `maker`, `kind`, `group_units`, `group_cloud`, `fw_version`, `release`, `fw_origin`, `build`, `edition`, `platform` |
| `bridge_update` | Each `update` report | `prev_version` and the version, board and platform parameters of `bridge_report` |

`maker` puts integrations of one manufacturer together, so that a home that reaches Panasonic both ways doesn't count as mixed: `maker_count` over 1 is a home with several makers. The map is in the relay, so a new integration goes there before the firmware that has it.

### Reading the numbers

- Only owners who agreed are counted, so they are a lower bound, and nobody knows of how many.
- `fw_origin` tells official versions from builds of people's own. Filter on it to leave out forks that kept this project's address.
- A classic ESP32 without PSRAM that runs several devices may never have the memory to spare for a report, so such boards may count too low.
- Turning sharing off and on, or erasing the bridge, makes a new number: the same bridge then counts twice in a longer period. Compare days, not months.
- To add up devices, take a single day: every daily report holds the full count.

## Testing

- `make -C test/host test_usage`: the report, the days, the tries.
- `node --test test/relay/`: the relay, with Analytics replaced.
- On a board: build with `KB_USAGE_URL` set to a server on the computer, or to `…/usage/test`.
