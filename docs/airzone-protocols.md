# Airzone Local API

Airzone makes controllers for other makers' air conditioners. Its **Aidoo Pro** is wired to one indoor unit, and its zone systems divide the air of one ducted unit among several rooms, each with a thermostat. Both answer the same HTTP interface on the home network, the Local API, without an account, Airzone's cloud or the internet. One integration, `kb_int_airzone`, therefore reaches air conditioners of any make that Airzone builds a controller for, among them makes that have no local interface of their own.

Written from Airzone's [published description](https://developers.airzonecloud.com/) of the interface (version 1.78), with what an open-source client reports about real devices: [aioairzone](https://github.com/Noltari/aioairzone), which Home Assistant uses. Run on an ESP32-S3 against a stand-in only. **Never run against a real device.**

The code is split as in the other integrations: `src/az_proto.c` holds everything that can be pure C (HTTP replies, the JSON, a zone both ways) and is host-tested in `test/host/test_airzone.c`; `src/az_http.c` is one request on a socket; `src/kb_int_airzone.c` is discovery, the devices and the kb_core glue.

| | |
|---|---|
| Integration | `airzone`, brand "Airzone", protocol "Local API" |
| Unit ID | `airzone:<MAC address, 12 hex digits>-<system>-<zone>`, never changes |
| Kind | `climate`, one unit per zone |
| Bridges | full only |

## Which devices

- **Aidoo Pro**, for every make it exists for: one system with one zone, `1-1`. The plain Aidoo Wi-Fi has no Local API.
- **Zone systems** with Airzone's web server (5G, Wi-Fi or Hub): up to 32 systems of up to 32 zones. Each zone with air is a unit.
- **Listed as not supported**: ventilation with heat recovery, air-to-water heat pumps and hot water, which need device kinds the bridge doesn't have or doesn't offer here. They are told by `system_technology`, and where a device doesn't send that, by fields only they have (`erv_…`, `hp_configuration`) or a heating limit above 45 °C.
- **Firmware** that gives no MAC address at `/webserver` is too old: such a device can't be told from another, so it isn't listed, and the log says so.

## Transport

HTTP on TCP port 3000, paths under `/api/v1/`, JSON both ways. Newer firmware also has HTTPS on port 3443, with a certificate the device makes itself; the bridge uses HTTP, which every device has.

- **Headers and body go out in one piece.** Older firmware doesn't understand a request whose body comes in a second segment, which is how ESP-IDF's HTTP client sends it. The bridge therefore has a small client of its own.
- **One request at a time per device**, 300 ms apart. A device asked by two clients at once calls a request malformed or closes the connection. Such an answer is asked for once more after a second; that covers a home where Home Assistant asks the same device. A write is repeated too: it states values rather than changes, so one that arrives twice does no harm.
- A connection may take 5 s and a request 10 s. A reply is at most 64 KB; it ends by its length, its last chunk, the end of the connection, or the end of its JSON when it says none of these.
- Errors come as `{"errors": [...]}` with HTTP 500, some of them misspelled ("not avaiable"), so words are looked for rather than whole texts.
- Keys are compared without regard to capitals, which vary between firmware versions.

## Finding devices

- **Search**: mDNS for `_http._tcp`, taking the hosts named as Airzone names its devices: `AZP` and more for an Aidoo Pro, `AZW` and more for a web server, each with the end of its MAC address. Each is then asked `/webserver`, its systems and its zones.
- **Enter IP Address** takes an address or a host name, with a port when it isn't 3000.
- Zones are named as in Airzone's app. One without a name is called "Aidoo Pro" or "Airzone" with the end of the MAC address, on a zone system also with its numbers.
- **A new address**: before a device is used, `/webserver` must give the MAC address the units were added with, so that a change doesn't reach another device. It is asked again about once a minute, after any failure, and whenever the bridge has been off the network. What is left is a device that takes over the address within that minute without a single request failing. After three failures in a row the bridge searches for it, at most every ten minutes, and stores the address where it answers.

## Reading

| Request | Body | Gives |
|---|---|---|
| `POST webserver` | none | MAC address, kind of device (`ws_type`), firmware |
| `POST hvac` | `{"systemID": 127}` | the systems: technology, family, and for an Aidoo Pro the air conditioner's make |
| `POST hvac` | `{"systemID": 0, "zoneID": 0}` | every zone of every system |
| `POST hvac` | `{"systemID": n, "zoneID": 0}` | the zones of one system, where a device refuses system 0 or its answer would be too long |

**One reading serves every unit of a device.** Each unit is polled every 30 s, but a reading less than 25 s old is given to a unit that hasn't had it yet, so a system of eight zones is asked once in 30 s, not eight times. The same holds for a reading that failed: a device that is off is waited for once a round. No reading begins before a change has settled (1.5 s after it), and until then the next change is compared with what the device has confirmed. When a reading shows another zone's mode, power, speed or target changed, that zone is polled at once, without another request.

What the bridge makes of a zone:

| Field | Use |
|---|---|
| `on` | power |
| `mode` | 1 stop (shown as off), 2 cool, 3 heat, 4 fan, 5 dry, 6 auxiliary heat (shown as heat), 7 auto |
| `modes` | the modes to choose from. Only the **main zone** of a system has it |
| `master_zoneID` | the zone that decides the mode, where it is told |
| `setpoint`, `coolsetpoint`, `heatsetpoint` | the target, and with two targets those of cool and heat |
| `double_sp` | Auto keeps between two targets; the bridge shows the middle |
| `minTemp`, `maxTemp`, and the same for cool and heat | the range |
| `temp_step`, `units` | the step, 0.5 when missing; 1 is Fahrenheit |
| `roomTemp`, `humidity`, `ext_temp` | the readings; `ext_temp` (outdoors) only from an Aidoo Pro |
| `speeds`, `speed_values`, `speed` | how many speeds or which, 0 is automatic |
| `slats_vswing`, `slats_hswing` | swing, where the zone has it |
| `air_demand`, `cold_demand`, `heat_demand`, `floor_demand` | whether the zone is being cooled or heated now |
| `errors` | the zone's own errors, written to the log when they change |

- **Impossible values** are left out: 6553.5 for a missing target, 0 for a missing sensor, limits in Fahrenheit ten times too small.
- **Fahrenheit** targets are shown to the nearest half degree Celsius, which names the same degree Fahrenheit on the way back. A press of plus or minus always moves the device by a degree at least.
- **What a unit can do only grows.** A field that a reading leaves out must not make the home apps build the accessory again. One range covers every mode; a target outside the present mode's own is brought into it when it is sent.

## Changing

`PUT hvac` with `systemID`, `zoneID` and the values. **`zoneID` is never 0**, which would change every zone.

- The mode, the power, the speed and the swing go in one request, the target in a second one after it, since the target belongs to the mode the zone is in by then.
- With two targets, a target set in Auto moves both, as far apart as they were.
- **The mode belongs to the main zone.** It is the same for every zone of a system, and thermostats of the others don't offer it either. So another zone's page shows the mode without buttons, and where to change it (`mode_by`). A home app offers the modes all the same. One the system isn't in is left out, and the target that came with it, which was meant for that mode; the power, the fan and the swing go out. So choosing a mode in a home app turns the room on, in the mode the system is in, and the app returns to that mode at once.
- **A target belongs to its mode.** One for a mode the zone isn't in goes to `coolsetpoint` or `heatsetpoint` where the zone has them, and else nowhere: 20 °C meant for heating must not become what a room is cooled to. MQTT sends a mode and its target one after the other, so a target right after a mode that was left out counts as that mode's.
- **A scene for every room** tells all zones at once, in any order. A zone that is told another mode than the system's therefore waits 3 s and looks once more whether the main zone has got it meanwhile, before it leaves the mode out. A zone told only to turn off doesn't wait, whatever mode comes with it.
- A system stopped in its main zone can't be turned on from another: that is refused, with the reason in the log. Turned on at the main zone, it goes back to the mode it was in.

The bridge never writes names, sleep timers, air quality settings, a system's configuration or `integration`, and never asks `/iaq`: a system without an air quality sensor was reported to keep that request waiting for seconds and then close the connection.

## Not verified

No real device has been tried. To find out first:

- whether a device lists itself over mDNS as shipped, or only after a setting is changed;
- whether an Aidoo Pro always counts its zone as 1 of system 1;
- how long after a change a reading still shows the old value (the bridge waits 1.5 s);
- whether Airzone's zone systems with more than one main zone say which one a zone follows.
