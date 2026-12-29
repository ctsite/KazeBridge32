# Usage statistics

From 1.0.0 a bridge can report, once a day and only after its owner agreed, on which version and board it runs, how many devices of which brands and models it controls, how often it restarts or crashes, and where. The reports are for making the project more stable and for knowing which brands and models to work on: they show what is in use and where it fails (user's requests, 2026-12-26 and, for the models, 2026-12-28).

What visitors of the project's site and owners of a bridge are told is on the [privacy page](https://kazebridge32.ctsite.cc/privacy/). It and this document change together.

## Principles

- **Nothing is sent before somebody chooses Share.** The question is never answered in advance, closing it is no answer, and "Don't Share" is as easy to reach as "Share".
- **Honest words that invite a yes.** The question starts from what the statistics help with, and a yes is thanked for (user's decision, 2026-12-28, replacing the neutral words of 2026-12-26). Every sentence is true and found here or on the privacy page: no promise about a model or a fix, no hurry, no blame for a no. They aren't called anonymous, since a report carries an ID that stays the same; the question says so instead (user's decision, 2026-12-28).
- **What is asked for is what is sent.** The question names what a report tells in broad terms, who gets it and what is never in it. **Details** opens **What Is Sent**: this bridge's own numbers and the whole report as the bridge would send it now.
- **No secret on the bridge.** Google Analytics takes reports from anyone who has its API secret. The bridge has none: it posts to a relay on the project's own host, and only the relay has the secret.
- **Every build asks.** A build of one's own asks the same question and needs the same yes, and its reports say that it isn't an official one (user's decision, 2026-12-26).
- **Asked once per question, not per version.** The answer is on the bridge and outlives every change of firmware. Only when a report comes to tell more than people were asked about is everybody asked again, whatever they answered before, and nothing is sent until they choose Share (user's decision, 2026-12-28).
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
| `use_answer` | Which question that answered, and the random number a yes made: `2 1804289383.846930886`, or `2 ` for a no. From 1.0.3 on ([below](#asking-again)) |
| `use_seen` | The number of the last question that opened by itself, so that each does so only once |
| `use_host` | The host the yes was given for, such as `kazebridge32.ctsite.cc` |
| `use_id` | The random number the reports carry, two numbers and a dot, such as `1804289383.846930886` |
| `use_at` | When the last `first` or `daily` report was sent |
| `use_fw` | The version in the last report |
| `restarts` | Restarts by cause since the last `first` or `daily` report, and which build they belong to ([below](#restarts-and-crashes)). `kb_settings` counts them at every start, whether or not anybody shares |

- **Turning it on** makes a new number. **Turning it off** deletes the number and the notes about the last report, so a later yes can't be connected with an earlier one. Both clear the counted restarts, so nothing from before a yes is ever told.
- **Reports to another address.** When `KB_USAGE_URL` of the running build names another host than `use_host`, sharing is off there: nothing is sent, the API and the switch say so, and nobody is asked. The log notes it once after a start. Whoever wants to share with that host turns the switch on, which makes a new number and replaces the earlier yes. Otherwise the records stay as they are, and a build that reports to the first host goes on where it stopped. The port and the path don't matter.
- **Not in backups.** A backup restored on another bridge must not carry the number there, nor undo a choice made since.
- **Erase All Settings** takes everything away, and the question comes again.
- **Changing the firmware** changes nothing, and nobody is asked again as long as the question is the same: not after an update or a way back, not with a build of one's own in place of an official one or the other way round, and not after the web installer without its erase. A version before 1.0.0 ignores the records, and a later one finds them. Erasing the flash, which writing a `-factory.bin` does as well, takes every setting away, this one included.

### Asking again

`USAGE_QUESTION` in `kb_usage_report.h` is the number of the question. It goes up by one whenever a report comes to tell more than the question before it said.

| Question | From | A report tells |
|---|---|---|
| 1 | 1.0.0 | Versions, boards, devices by brand and kind, restarts and crashes |
| 2 | 1.0.3 and its betas | Also each device's model, and how the bridge reaches it |

- **An answer counts for its own question only.** After an update that brings a new one, the choice is open again after a yes and after a no: the question opens by itself once more, the same as for anybody else, and the card on Status keeps it. The [privacy page](https://kazebridge32.ctsite.cc/privacy/) and the release notes tell what is new. Nothing is sent meanwhile.
- **Yes again** goes on with the bridge's number, so that it still counts as one bridge. What was counted while the question was open is cleared. **No** deletes the number, like turning sharing off.
- **Going back** to a version with the earlier question finds the earlier answer, as long as nobody gave a new one: a yes covered what that version sends.
- **An answer given there doesn't count here.** Older versions leave `use_answer` alone, and a yes of theirs makes another number than the one in it, so this version asks.
- A yes given for another address stays as it was: sharing is off, and nobody is asked.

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
  "schema": 2,
  "report": "daily",
  "id": "1804289383.846930886",
  "firmware": "1.0.3",
  "official": true,
  "build": "esp32s3",
  "channel": "stable",
  "edition": "full",
  "psram": true,
  "platform": "matter",
  "paired": true,
  "mqtt": false,
  "uptime_h": 17,
  "restarts": {"power": 0, "planned": 1, "rollback": 0, "low_voltage": 0, "crash": 2, "watchdog": 0, "other": 0},
  "crash_after_h": 5,
  "crash_at": "4201848e 42018a10 4201b0c4",
  "units": 3,
  "groups": [
    {"brand": "daikin", "kind": "climate", "protocol": "DSIOT", "model": null, "units": 2, "cloud_units": 0},
    {"brand": "panasonic", "kind": "dehumidifier", "protocol": "Smart App", "model": "F-Y00XX", "units": 1, "cloud_units": 1}
  ]
}
```

| Field | Meaning |
|---|---|
| `schema` | The format's number: 1 up to 1.0.2, 2 from 1.0.3 on, which adds `protocol` and `model` |
| `report` | `first`, `daily` or `update` |
| `updated_from` | With `update` only: the version in the report before |
| `id` | The random number |
| `firmware` | The version, `1.2.3` or `1.2.3-beta.4`. What a build of one's own adds to it is left out, since it may say whose it is; `0.0.0` when it is no such version |
| `official` | Whether the running image carries the project's signature. The bridge says so itself; the relay can't check it |
| `build`, `channel` | The build, as in a release file's name (a name of one's own from `KB_OTA_BUILD` is reported as the chip), and the update channel |
| `edition`, `psram` | [Full or reduced](architecture.md#full-and-reduced-bridges), and whether there is PSRAM |
| `platform`, `paired` | `homekit`, `matter` or `none` (not chosen yet, or off), and whether at least one controller is paired |
| `mqtt` | Whether MQTT is on |
| `uptime_h` | Whole hours since the last start |
| `restarts` | How often the bridge restarted since the last `first` or `daily` report, by cause; at most 999 each |
| `crash_after_h` | Whole hours it had run when it last crashed or hung, 0 for less than one. `null` without a crash in `restarts`, or when that isn't known |
| `crash_at` | Where in the firmware that was: up to eight addresses in hex, the crash first, then its callers ([below](#where-it-crashed)). `null` when `crash_after_h` has nothing to tell either, when no address is known, and always in a build of one's own |
| `units` | How many devices the bridge controls. Those of brands or kinds this version doesn't support don't count |
| `groups` | The same devices by integration, kind, protocol and model, sorted, each combination once; `cloud_units` of them are reached through the maker's cloud |
| `protocol` | How the bridge reaches them, by the name on the device's page (`DSIOT`, `BRP072C`, `Comfort Cloud`). `null` before the bridge knows |
| `model` | What the device or its service gives as its model ([below](#models)), else `null` |

**What is never in it:** the log, the text and the task of a crash (both can name a device), the bridge's name or ID, MAC and IP addresses, the Wi-Fi network, the names and serial numbers of devices, account names, and anything somebody typed. A field that isn't in the table is refused by the relay, so adding one takes a new version of the relay, this document and the privacy page first.

### Models

Which brands and models are in use says where work is worth it (user's request, 2026-12-28). The brand alone doesn't: Daikin's adapters speak five protocols, some of which nobody has reported on.

- **Many devices don't tell.** Daikin's DSIOT adapters often say only `RA`, older ones `aircon`, and `WF-RAC` is the adapter. That is why the protocol is sent too. For some brands the model is the adapter's or the controller's.
- **Only what looks like a model is sent:** 2 to 31 plain letters, digits and `./()+_-`, with a digit among them (`usage_model`). A placeholder has none.
- **Never what could tell one device from another of the same model:** no text with eight digits or twelve hexadecimal ones in a row, nor one with the device's own serial number or ID in it. `null` then.
- An integration whose field is only thought to be the model says so (`model_unsure` in `kb_integration.h`), and its models are left out until somebody has compared one with a real unit: Mitsubishi Electric Taiwan.
- With more than 23 groups, which takes as many different models, all of them are counted without their models, so that every device still counts.

### Restarts and crashes

| Cause | Counts |
|---|---|
| `power` | The power was connected again, or somebody pressed the reset button |
| `planned` | Somebody asked for it on the settings page, or an update was installed |
| `rollback` | An update went back to this version, because its self-test failed or it crashed before passing it |
| `low_voltage` | The supply dropped too low (brownout) |
| `crash` | The firmware crashed |
| `watchdog` | The chip's watchdog ended a hang |
| `other` | Anything else |

- They are counted at the very beginning of a start, so that a bridge that crashes a few seconds later, over and over, counts every time. It reports once it stays up for 10 to 20 minutes, still once a day.
- **They belong to one build.** When another image starts, told apart by its hash, the counts begin at zero: a new version doesn't answer for the crashes of the one before. What the old one had counted since its last report is lost, a day's worth at most.
- A report that arrived but whose answer got lost is sent again with the same counts.

### Where it crashed

The counts say which version and board to look at, `crash_at` which line (user's decision, 2026-12-26). The panic handler already notes the addresses for the log and Bridge Information (`kb_crash.c`); the report takes the last crash's.

- **One address isn't enough.** After `abort()`, a failed check or a bad pointer handed to `memcpy`, the crash itself is always in the same few functions, and only the callers tell one from another. Eight addresses still fit one Analytics value of 100 characters.
- **Only addresses of code.** A damaged stack can hold anything, a password included, so an address counts only when it lies in this image's code or the chip's ROM, and nothing behind the first one that doesn't is taken (`kb_crash_where`).
- **The ESP32-C6 has one or two:** its panic handler leaves no callers, so it is the crash and, after `abort()`, who called that.
- After `watchdog` it is what ran when the watchdog ended the hang, which is often the cause, but not always.
- An update that crashed and went back (`rollback`) leaves none, since the addresses belong to the other version.
- A build of one's own leaves it out: only whoever built it has the file to look it up in.

Every release has that file for each build, `symbols-<version>-<build>.elf.gz` ([firmware-update.md](firmware-update.md#release-source)). With the version and build of the event:

```sh
gh release download 1.0.0 -R ctsite/KazeBridge32 -p symbols-1.0.0-esp32s3.elf.gz && gunzip symbols-1.0.0-esp32s3.elf.gz
xtensa-esp32s3-elf-addr2line -pfiaC -e symbols-1.0.0-esp32s3.elf 4201848e 42018a10 4201b0c4
```

For the classic ESP32 the tool is `xtensa-esp32-elf-addr2line`, for the C6 `riscv32-esp-elf-addr2line`. Addresses from `40000000` to `4006ffff` are the chip's ROM, which the file doesn't name.

`test/fixtures/usage/` holds one report of each shape. The firmware's host test makes exactly these, and the relay's test reads them, with those of schema 1 (`-1`), which stay as they are. `models.json` there is what counts as a model, for both.

## The relay

`relay/usage/worker.mjs`, a Cloudflare Worker on the project's own host. The bridges' own address there never changes; what is behind it may.

| Request | Answer |
|---|---|
| `POST /usage/v1` with a good report | `204` once Analytics has taken it |
| The same with anything wrong | `400` with `error` and the first bad `field`; `411`, `413`, `415` for the length, the size and the type |
| `GET /usage/v1` | `{"schemas": [1, 2]}`, to see that it runs and which formats it takes |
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
| `bridge_health` | The same reports | `uptime_h`, `uptime_range`, `restarts` (all causes), `crashes` (`crash` and `watchdog`), `hangs` (`watchdog` alone), `rollbacks`, `low_voltage`, `power_ons`, `crashed` (yes or no), `crash_after` (a range), `crash_at` (`none` without a crash, `unknown` without a place), `brands`, `psram`, and the version, board and platform parameters of `bridge_report` |
| `unit_group` | Each group in it | `brand`, `maker`, `kind`, `unit_protocol`, `unit_model` (both `unknown` when the bridge doesn't know, and missing in reports of schema 1), `group_units`, `group_cloud`, `fw_version`, `release`, `fw_origin`, `build`, `edition`, `platform` |
| `bridge_update` | Each `update` report | `prev_version` and the version, board and platform parameters of `bridge_report` |

Analytics takes 25 events in one request and 25 parameters in one event. Hence at most 23 groups in a report, and `bridge_health` as an event of its own, which is full: with `debug_mode` of the test path it has 25.

`maker` puts integrations of one manufacturer together, so that a home that reaches Panasonic both ways doesn't count as mixed: `maker_count` over 1 is a home with several makers. The map is in the relay.

**A new integration needs no change here** (from 1.0.3's relay on): brands, kinds, protocols and models are values, not definitions, so new ones appear in Analytics by themselves, and the relay passes on every name an official version gives, in the shape it checks. Two things still need a hand:

- Another integration of a manufacturer that already has one gets a line in the relay's map, or it counts as a manufacturer of its own. Its brand is right either way.
- A new *field* of the report takes a new schema, a custom dimension in Analytics, the privacy page and the question ([above](#asking-again)).

Builds of one's own can have integrations of any name, which could say whose they are: from those the relay takes only the names it knows, and the rest become `other`.

### Reading the numbers

- Only owners who agreed are counted, so they are a lower bound, and nobody knows of how many.
- `fw_origin` tells official versions from builds of people's own. Filter on it to leave out forks that kept this project's address.
- A classic ESP32 without PSRAM that runs several devices may never have the memory to spare for a report, so such boards may count too low.
- Turning sharing off and on, or erasing the bridge, makes a new number: the same bridge then counts twice in a longer period. Compare days, not months.
- How stable a version is: `crashes` by `fw_version`, divided by the number of `bridge_health` events, which is about the crashes per bridge and day; and how many bridges have `crashed` = `yes`. Leave `low_voltage` and `power_ons` out of that: they are about the power supply, though unsteady power also causes crashes.
- Where a version crashes: `bridge_health` events by `crash_at`, with `fw_version` and `build`, since the same address is another place in another build. It is the last crash of each report only.
- A bridge that never stays up long enough to report isn't in the numbers.
- To add up devices, take a single day: every daily report holds the full count.
- Which brands and models are in use: `unit_group` events by `brand` (or `maker`), `unit_protocol` and `unit_model`, adding up `group_units`.
- From 1.0.3 on every bridge is silent until its owner has answered the new question, so the number of bridges drops with that version and comes back only in part.

## Testing

- `make -C test/host test_usage`: the report, the restarts, the days, the tries.
- `node --test test/relay/`: the relay, with Analytics replaced.
- On a board: build with `KB_USAGE_URL` set to a server on the computer, or to `…/usage/test`.
