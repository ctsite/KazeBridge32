#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""A fake KazeBridge32 for working on the web UI without hardware.

    python3 tools/mock_server.py [--port 8080] [--scenario key=value,...]

Builds the page with tools/build_web.py, serves it, and answers the whole
HTTP API of docs/http-api.md, including the /api/ws WebSocket, with made-up
data. Standard library only.

Every value here is fake: the network names, the 192.0.2.x (TEST-NET-1)
addresses, the 02:00:00 MAC addresses, the pairing codes and the versions.

The website's demo (site/assets/demo.js) answers the settings side of the
same API in the browser; an API change goes into both.

Hotspot or home network: a request to http://localhost:<port> counts as
coming from the setup hotspot, and one to http://127.0.0.1:<port> as coming
from the home network. The bridge reports 127.0.0.1:<port> as its home
address, so the "joined" screen's automatic move can be acted out in one
desktop browser. Override with via=hotspot or via=home.

Scenarios pick the outcome of each action. Set them with --scenario, or
while running with GET /api/mock?key=value (from the address bar) or POST
/api/mock {"key": "value"}. GET /api/mock/reset starts over.
"""

import argparse
import base64
import hashlib
import json
import os
import random
import re
import socket
import struct
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit

# The shared language module; no bytecode cache in the source tree.
sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import i18n  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
DIST = ROOT / "web" / "dist"
I18N_SRC = i18n.I18N_DIR

SCENARIOS = {
    "mode": (["setup", "normal"], "start in setup mode or after setup"),
    "admin": (["unset", "set", "declined"], "admin password already set (password: kazebridge), or declined"),
    "via": (["auto", "hotspot", "home"], "where requests come from; auto: by host name"),
    "wifi": (["ok", "wrong_password", "not_found", "no_ip"], "outcome of joining Wi-Fi"),
    "credential": (["ok", "rejected", "unreachable", "tls_failed", "busy"], "adapter key check (13 equal digits are always rejected)"),
    "account": (["ok", "rejected", "unreachable", "no_memory", "code_expired", "locked", "terms",
                 "code_app", "code_sms"], "cloud account sign-in"),
    "link": (["ok", "expired", "rejected", "unreachable", "slow", "elsewhere"],
             "signing in on the service's own page (Xiaomi Home): a made-up page with a button, one that expires after 15 s, another account, "
             "no answer, 6 s to get the page, or devices in a region other than the one chosen"),
    "devlist": (["ok", "empty", "failed", "missing"], "an account's device list, read after sign-in and at each search: devices, none, unreadable, or without a Dyson that is on the network"),
    "room": (["many", "one"], "how many more devices fit on the bridge, so a larger choice is added in part"),
    "netsearch": (["ok", "failed"], "Daikin's search on the network"),
    "probe": (["found", "not_found", "tls_failed", "not_ready"], "Add by IP Address (a SkyFi adapter, which asks for its password)"),
    "upload": (["auto", "ok", "unsigned", "bad_signature", "damaged", "install_failed", "wrong_chip", "wrong_build",
                "not_firmware"],
               "firmware upload; auto: by content (0xE9 first byte, else not_firmware)"),
    "build": (["official", "own"], "the running version is the project's, or somebody's own build, which may always go back"),
    "update": (["available", "latest", "check_failed"], "Check for Updates"),
    "look": (["later", "done"], "the bridge's own daily look for a new version: still to come, or done, with what `update` and the channel give"),
    "channels": (["stable", "both"], "update channels offered: Stable only, as official builds now, or Stable and Beta (KB_OTA_BETA_URL)"),
    "size": (["known", "unknown"], "Install: download size known, or not (pct null, as from a server sending chunks)"),
    "platforms": (["both", "homekit"], "image with Matter, or HomeKit only (4 MB build), chosen from the start"),
    "platform": (["ok", "failed"], "starting the platform at the pairing screen"),
    "homeapp": (["on", "off"], "after setup: a platform runs, or HomeKit and Matter are turned off"),
    "integrations": (["all", "daikin"], "every integration, as official images carry them; or Daikin only, as a custom build"),
    "edition": (["full", "no_psram", "flash"], "a full bridge, or a reduced one: no PSRAM, or the 4 MB build"),
    "accounts": (["none", "signed_in", "error"], "the cloud accounts' state at start (with integrations=all)"),
    "sessions": (["drop", "keep"], "whether a restart ends login sessions"),
    "mqtt": (["ok", "error"], "MQTT connection result"),
    "command": (["ok", "ignored"], "unit controls: applied after a moment, or accepted but never confirmed by the unit"),
    "power": (["steady", "brownouts"], "the bridge's power: steady, or three low-voltage restarts since it was connected"),
    "ws": (["on", "off"], "live updates over /api/ws, or refused so the page falls back to polling"),
    "usage": (["ask", "again", "unanswered", "on", "off", "checking", "none"],
              "usage statistics: never asked, answered before a report told more, asked but not answered, on, off, the bridge still finding out who "
              "signed its image (for 15 s), or a build without them"),
    "usage_save": (["ok", "fail"], "saving the choice about usage statistics"),
    "tls_slots": (["4", "3"], "TLS slots of a full bridge; with 3, the connection limit (signed-in Hitachi and Exosite "
                  "accounts, MQTT over TLS) is reached with two of them"),
}
DEFAULTS = {k: v[0][0] for k, v in SCENARIOS.items()}

ADMIN_PASSWORD = "kazebridge"
# Accounts whose session keeps a TLS connection open, as their firmware
# declares (keeps_tls); they and MQTT over TLS count against the
# connection limit.
KEEPS_TLS = {"hitachi", "exosite"}
# The kinds each platform shows; None for every kind (kb_platform_t.kinds).
PLATFORM_KINDS = {"homekit": None, "matter": ["climate", "air_purifier", "ventilator", "fan"]}
BRIDGE_ID = "0A1B"
# Matter fabrics once paired: Apple Home's two (the home, and the iPhone's
# own list), plus Google Home after setup (docs/homekit-matter.md#matter).
FABRICS = [
    {"id": 1, "vendor_id": 0x1349, "label": "Home"},
    {"id": 2, "vendor_id": 0x1384, "label": ""},
    {"id": 3, "vendor_id": 0x6006, "label": "Google Home"},
]
VERSION = "0.1.0"
PREVIOUS = "0.0.9"
LATEST = "0.2.0"
# What each channel offers: its latest version and that version's notes.
RELEASES = {
    "stable": (LATEST, ["Mock release note: faster reconnects", "Mock release note: new log lines",
                        "Mock release note: fixes a made-up bug"]),
    "beta": ("0.3.0-beta.1", ["Mock beta note: a new brand to try", "Mock beta note: energy readings over Matter"]),
}


def version_key(v):
    """Release order as the firmware compares (kb_version_compare): a pre-release sorts before its release."""
    core, _, pre = v.partition("-")
    nums = [int(x) if x.isdigit() else 0 for x in core.split(".")]
    return (nums, 0 if pre else 1, [int(x) if x.isdigit() else x for x in pre.split(".")] if pre else [])
HOSTNAME = "kazebridge32-%s" % BRIDGE_ID.lower()
HOTSPOT_NET = (0xC0A80400, 0xFFFFFF00)

NETWORKS = [
    {"ssid": "Home Network", "rssi": -48, "level": 3, "secure": True, "channel": 6},
    {"ssid": "Home Network IoT", "rssi": -55, "level": 3, "secure": True, "channel": 6},
    {"ssid": "我家的網路", "rssi": -63, "level": 2, "secure": True, "channel": 11},
    {"ssid": "ゲストWi-Fi", "rssi": -69, "level": 2, "secure": True, "channel": 1},
    {"ssid": "A Very Long Network Name That Does Not Fit On One Line", "rssi": -74, "level": 1, "secure": True, "channel": 3},
    {"ssid": "Open Network", "rssi": -80, "level": 1, "secure": False, "channel": 1},
]


def now():
    return time.time()


def fake_qr(size, seed):
    """A QR-looking module matrix: finder patterns, timing lines and noise.

    It doesn't scan; it shows whether the page draws the matrix the right
    way round (three finders, dark module next to the bottom-left one).
    """
    rnd = random.Random(seed)
    g = [[rnd.random() < 0.45 for _ in range(size)] for _ in range(size)]

    def finder(ox, oy):
        for y in range(-1, 8):
            for x in range(-1, 8):
                X, Y = ox + x, oy + y
                if 0 <= X < size and 0 <= Y < size:
                    r = max(abs(x - 3), abs(y - 3))
                    g[Y][X] = 0 <= x < 7 and 0 <= y < 7 and (r == 3 or r <= 1)

    finder(0, 0)
    finder(size - 7, 0)
    finder(0, size - 7)
    for i in range(8, size - 8):
        g[6][i] = g[i][6] = i % 2 == 0
    g[size - 8][8] = True
    rows = bytearray()
    for y in range(size):
        for b in range(0, size, 8):
            byte = 0
            for i in range(8):
                x = b + i
                byte = (byte << 1) | (1 if x < size and g[y][x] else 0)
            rows.append(byte)
    return base64.b64encode(bytes(rows)).decode()


# Made-up models, for the kinds whose services tell one; Daikin's adapters often don't.
MODELS = {"dehumidifier": "F-Y00XX", "air_purifier": "F-P00X"}


class Bridge:
    """The fake bridge's whole state. One lock guards it."""

    def __init__(self, scenario, port):
        self.sc = dict(scenario)
        self.port = port
        self.lock = threading.RLock()
        self.ws = []
        self.down_until = 0
        self.reset()

    # ---- state -----------------------------------------------------------

    def reset(self):
        sc = self.sc
        normal = sc["mode"] == "normal"
        self.mode = sc["mode"]
        self.admin = sc["admin"]
        self.admin_password = ADMIN_PASSWORD
        self.sessions = {}
        self.stay = []  # devices that stay signed in, over restarts too
        self.failed_logins = 0
        self.lang = None
        # An image with one platform reports it as chosen from the start;
        # in setup it runs only once the pairing screen starts it.
        self.platform = "homekit" if normal or sc["platforms"] == "homekit" else None
        if normal and sc["homeapp"] == "off":
            self.platform = "off"
        self.platform_running = normal and self.platform != "off"
        # When the fake controllers "pair": at once after setup, a few seconds
        # after a platform is chosen during setup.
        self.paired_at = 0 if normal else None
        # DELETE /api/pairing: no controller pairs again until a reset;
        # DELETE /api/pairing/<id> drops one Matter fabric.
        self.unpaired = False
        self.fabrics_gone = set()
        self.setup_screen = None
        self.started = now()
        self.boot_count = 7
        self.restart_reason = "power_on"
        self.version, self.previous = VERSION, PREVIOUS
        self.slot = "ota_0"
        self.ota = {"phase": "idle", "pct": None, "error": None, "version": None}
        self.channel = "stable"
        self.signed_only = True
        self.looked = self.sc["look"] == "done"
        self.own = sc["build"] == "own"
        self.usage_reset()
        self.scan = {"scanning": False, "networks": []}
        self.hostname = HOSTNAME
        self.ipv4 = {"mode": "dhcp", "ip": "", "netmask": "", "gateway": "", "dns": ""}
        self.tz = {"auto": True, "name": "", "rule": "", "offset_min": 0}
        self.wifi = {"phase": "idle", "error": None, "ssid": None, "ip": None, "hostname": HOSTNAME + ".local"}
        self.joined_at = 0
        # A page on the home network means the bridge already joined it,
        # as after Wi-Fi from the web installer.
        self.net_ssid = None
        if normal or sc["via"] == "home":
            self.wifi.update(phase="joined", ssid="Home Network", ip=self.home_ip())
            self.net_ssid = "Home Network"
            self.joined_at = now() - (3600 if normal else 60)
        self.disc_running = False
        self.disc_failed = set()  # integrations whose last device list couldn't be read
        self.probe = None
        self.kumo_ip = None  # where Enter IP Address found a kumo adapter
        self.candidates = []
        self.accounts = {}
        self.integrations = [{"id": "daikin", "brand": "Daikin", "probe": True, "account": None}]
        # A reduced bridge registers Daikin only, whatever the image has.
        if sc["integrations"] == "all" and not self.reduced():
            self.integrations += [
                # Its account has the adapter that "daikin" can only list
                # (Guest Room).
                {"id": "onecta", "brand": "Daikin Onecta", "probe": False, "account": "email", "cloud": True},
                {"id": "skyporthome", "brand": "Daikin SkyportHome", "probe": False, "account": "email", "cloud": True},
                {"id": "panasonic", "brand": "Panasonic", "probe": False, "account": "email"},
                # Comfort Cloud and airCloud Go run on tokens: no password is
                # kept. Comfort Cloud asks some accounts for a code (try
                # account=code_app or code_sms).
                {"id": "comfortcloud", "brand": "Panasonic Comfort Cloud", "probe": False, "account": "email",
                 "cloud": True, "token_only": True},
                {"id": "hitachi", "brand": "Hitachi", "probe": False, "account": "email", "cloud": True},
                {"id": "aircloud", "brand": "Hitachi airCloud Go", "probe": False, "account": "email_phone",
                 "cloud": True, "token_only": True},
                {"id": "exosite", "brand": "Exosite", "probe": False, "account": "email", "cloud": True},
                {"id": "mhi", "brand": "Mitsubishi Heavy Industries", "probe": True, "account": None},
                {"id": "echonet", "brand": "ECHONET Lite", "probe": True, "account": None},
                {"id": "airzone", "brand": "Airzone", "probe": True, "account": None},
                {"id": "airmon", "brand": "AIRMON", "probe": False, "account": "email", "cloud": True},
                # Sign-in takes a code Dyson emails (account.code).
                # Its password isn't kept (account.keeps_password).
                {"id": "dyson", "brand": "Dyson", "probe": False, "account": "email", "code": True,
                 "token_only": True, "regions": DYSON_REGIONS},
                # Signs in on Xiaomi's own page; its devices are in one region.
                {"id": "mihome", "brand": "Xiaomi Home", "probe": False, "account": "user", "link": True,
                 "token_only": True, "regions": ["TW", "CN", "SG", "EU", "US", "IN", "RU"]},
                # Mitsubishi Electric Taiwan signs in with an email address
                # or a mobile number; Mitsubishi Electric adds interfaces
                # by address, or lists a MELCloud Home account's units.
                {"id": "melectw", "brand": "Mitsubishi Electric Taiwan", "probe": False, "account": "email_phone",
                 "cloud": True},
                {"id": "melec", "brand": "Mitsubishi Electric", "probe": True, "account": "email"},
                # The country picks the service: Comfort or kumo cloud.
                {"id": "kumo", "brand": "Mitsubishi Electric US/Canada", "probe": True, "account": "email",
                 "regions": ["US", "CA"]},
            ]
            start = {"none": ("none", None), "signed_in": ("connected", "me@example.com"),
                     "error": ("error", "me@example.com")}[sc["accounts"]]
            for g in self.integrations:
                if g["account"]:
                    self.accounts[g["id"]] = {"state": start[0], "user": start[1]}
        self.mqtt = {"enabled": normal, "host": "192.0.2.10", "port": 1883, "tls": False, "user": "mock",
                     "password_set": True, "topic": None, "telemetry_s": 60, "ha_discovery": True,
                     "state": "connected" if normal else "off", "error": None}
        self.link = {"state": "none"}   # a sign-in on a service's own page
        self.units = []
        if normal:
            for c in self.all_candidates("daikin")[:3]:
                self.units.append(self.unit_from(c))
            if not self.reduced():
                self.units[1]["errors_today"] = 2
                self.units[1]["last_error"] = "HTTP 429, retried after 2 s"
                self.units[2]["health"] = "offline"
                self.units[2]["last_ok"] = now() - 260
                self.units[2]["errors_today"] = 14
                self.units[2]["last_error"] = "Timeout after 20 s"
            self.units.append({
                "id": "fujitsu:2c3d4e5f6a7b", "integration": "fujitsu", "name": "Old Unit", "brand": "Fujitsu",
                "kind": "climate", "protocol": "", "cloud": False, "supported": False, "health": "unknown",
                "last_ok": None, "errors_today": 0, "state": None, "ip": None, "mac": None, "firmware": None,
                "last_error": None, "mqtt_topic": "%s/old_unit" % self.mqtt_topic()})
            if sc["integrations"] == "all":
                for c in self.all_candidates("panasonic")[:2]:
                    u = self.unit_from(c)
                    if self.reduced():
                        # Kept from a full bridge, as a reduced one keeps them.
                        u.update(supported=False, reason="needs_full", health="unknown", state=None, last_ok=None)
                    self.units.append(u)
        self.seq = 0
        self.logs = []
        self.log("I", "boot", "KazeBridge32 %s (mock), ESP32, restart reason: power_on" % self.version)
        self.log("I", "wifi", "hotspot KazeBridge32-%s up" % BRIDGE_ID if not normal else
                 "got IP %s, RSSI -58 dBm" % self.home_ip())
        if normal:
            self.log("I", "hap", "HomeKit bridge started, 2 controllers")
            self.log("I", "mqtt", "connected to 192.0.2.10:1883")
            self.log("W", "poll", "office  timeout after 20 s (retry 3/3)")
            self.log("E", "poll", "office  connect failed: EHOSTUNREACH")

    def home_ip(self):
        return "127.0.0.1:%d" % self.port

    def mqtt_topic(self):
        # The device topic: the one set on the MQTT tab, or kaze_<bridge ID>.
        return self.mqtt["topic"] or "kaze_" + BRIDGE_ID

    def reduced(self):
        return self.sc["edition"] != "full"

    def tls_keep_fits(self, who):
        """Whether who (an account or "mqtt") may keep a TLS connection: all slots but one may be kept.
        An account keeps one only while it has units."""
        kept = sum(1 for g in self.integrations if g["id"] in KEEPS_TLS and g["id"] != who
                   and self.accounts.get(g["id"], {}).get("state", "none") != "none"
                   and self.integration_units(g["id"]))
        if who != "mqtt" and self.mqtt["enabled"] and self.mqtt["tls"]:
            kept += 1
        return kept + 1 <= int(self.sc["tls_slots"]) - 1

    def integration_units(self, gid):
        return sum(1 for u in self.units if u["id"].split(":")[0] == gid)

    def current(self):
        """The addresses the bridge uses now (made up, apart from a static setting)."""
        if self.ipv4["mode"] == "static":
            return {k: self.ipv4[k] or self.ipv4["gateway"] for k in ("ip", "netmask", "gateway", "dns")}
        return {"ip": "192.0.2.30", "netmask": "255.255.255.0", "gateway": "192.0.2.1", "dns": "192.0.2.1"}

    def all_candidates(self, integration):
        base = {
            "daikin": [
                ("daikin:020000a10001", "Living Room", "DSIOT", "192.0.2.41", "ready", None, False),
                ("daikin:020000a10002", "Bedroom", "BRP072C", "192.0.2.42", "needs_credential", {"type": "digits", "length": 13}, False),
                ("daikin:020000a10003", "Office", "BRP069", "192.0.2.45", "ready", None, False),
                ("daikin:020000a10004", "和室", "AirBase", "192.0.2.46", "ready", None, False),
                ("daikin:020000a10005", "Guest Room", "", "192.0.2.48", "unsupported", None, False),
            ],
            # An adapter the account reaches takes the place of the row that
            # says the network can't. Heat pumps are listed, not supported.
            "onecta": [
                ("onecta:020000a10005", "Guest Room", "Onecta", None, "ready", None, True),
                ("onecta:020000a10006", "Nursery", "Onecta", None, "ready", None, True),
                ("onecta:020000a10007", "Heat Pump", "Onecta", None, "unsupported", None, True),
            ],
            # One unit is offline, and a thermostat can't be added.
            "skyporthome": [
                ("skyporthome:020000a10008", "Den", "SkyportHome", None, "ready", None, True),
                ("skyporthome:000000000000400080000000000000a1", "DaikinAP00000", "SkyportHome", None, "unsupported", None, True),
                ("skyporthome:000000000000400080000000000000a2", "Hallway", "SkyportHome", None, "unsupported", None, True),
            ],
            "panasonic": [
                ("panasonic:mock-dh-01", "Dehumidifier", "TaiSEIA", "192.0.2.61", "ready", None, False),
                ("panasonic:mock-ap-01", "Air Purifier", "Smart App", None, "ready", None, True),
                ("panasonic:mock-erv-01", "全熱交換器", "TaiSEIA", "192.0.2.62", "ready", None, False),
                ("panasonic:mock-fan-01", "電扇", "TaiSEIA", "192.0.2.63", "ready", None, False),
                # Every device on the account is listed; this one can't be added.
                ("panasonic:mock-wm-01", "洗衣機", "Smart App", None, "unsupported", None, True),
            ],
            "hitachi": [
                ("hitachi:mock-ac-01", "Study", "AirCloud Home", None, "ready", None, True),
                ("hitachi:mock-dh-02", "Dehumidifier", "AirCloud Home", None, "unsupported", None, True),
            ],
            "comfortcloud": [
                ("comfortcloud:00000000000000000000000000000001", "Living Room", "Comfort Cloud", None, "ready", None, True),
                ("comfortcloud:00000000000000000000000000000002", "Aquarea", "Comfort Cloud", None, "unsupported", None, True),
            ],
            "aircloud": [
                ("aircloud:jch-000000a1", "Guest Room", "airCloud", None, "ready", None, True),
            ],
            # Through the cloud, as every one is until Enter IP Address. The
            # account has the first one's local password, so that one moves
            # to the network. The country picks the cloud.
            "kumo": [
                ("kumo:0000p000q000a001f", "Den", "Kumo", self.kumo_ip, "ready", None, False) if self.kumo_ip else
                ("kumo:0000p000q000a001f", "Den", self.kumo_cloud(), None, "ready", None, True),
                ("kumo:0000p000q000a002f", "Loft", self.kumo_cloud(), None, "ready", None, True),
            ],
            "exosite": [
                ("exosite:02000000e0010000000000aa", "Storeroom", "Exosite", None, "ready", None, True),
                # Air conditioners on such an account are listed, not yet added.
                ("exosite:02000000e0020000000000bb", "Air Conditioner", "Exosite", None, "unsupported", None, True),
            ],
            "mhi": [
                # The module has no name of its own; the bridge names it by
                # the end of its ID.
                ("mhi:020000b10001", "MHI 0001", "WF-RAC", "192.0.2.71", "ready", None, False),
                ("mhi:020000b10002", "MHI 0002", "WF-RAC", "192.0.2.72", "ready", None, False),
            ],
            # Named by maker and product code, or by the end of the MAC address;
            # other devices for the air are listed, not supported.
            "echonet": [
                ("echonet:35420e2093d7a0e0-3001", "Panasonic CS-X404D2", "ECHONET Lite", "192.0.2.75",
                 "ready", None, False),
                ("echonet:428da1d70f16e892-3501", "Sharp 0002", "ECHONET Lite", "192.0.2.76",
                 "unsupported", None, False),
            ],
            # The zones of one device, by their names; one without a name gets
            # the end of the MAC address. What moves no cooled or heated air
            # is listed, not supported.
            "airzone": [
                ("airzone:020000f10001-1-1", "Aidoo Pro 0001", "Local API", "192.0.2.77", "ready", None, False),
                ("airzone:020000f20002-1-1", "Living Room", "Local API", "192.0.2.78", "ready", None, False),
                ("airzone:020000f20002-1-2", "Study", "Local API", "192.0.2.78", "ready", None, False),
                ("airzone:020000f20002-2-1", "Fresh Air", "Local API", "192.0.2.78", "unsupported", None, False),
            ],
            "airmon": [
                ("airmon:020000c10001", "Master Bedroom", "AIRMON", None, "ready", None, True),
            ],
            # Found on the network by mDNS; until the account is signed in,
            # their passwords are unknown and the page offers the sign-in.
            "dyson": [
                ("dyson:mock-tp-0001", "Pure Cool", "Dyson", "192.0.2.81", "ready", None, False),
                ("dyson:mock-hp-0002", "Pure Hot+Cool", "Dyson", "192.0.2.82", "ready", None, False),
            ][:1 if self.sc["devlist"] == "missing" else 2] + ([
                # Bought after the sign-in: only a new one brings its password.
                ("dyson:mock-hp-0002", "Dyson HP04", "Dyson", "192.0.2.82", "needs_credential", {"type": "account"}, False),
            ] if self.sc["devlist"] == "missing" else []) if self.accounts.get("dyson", {}).get("state") == "connected" else [
                ("dyson:mock-tp-0001", "Dyson TP04", "Dyson", "192.0.2.81", "needs_credential", {"type": "account"}, False),
                ("dyson:mock-hp-0002", "Dyson HP04", "Dyson", "192.0.2.82", "needs_credential", {"type": "account"}, False),
            ],
            "mihome": [
                ("mihome:mock-mi-ac-01", "客廳空調", "MIoT", "192.0.2.91", "ready", None, False),
                ("mihome:mock-mi-bath-01", "浴室暖風機", "MIoT", "192.0.2.93", "ready", None, False),
                ("mihome:mock-mi-fan-01", "Standing Fan", "MIoT", "192.0.2.92", "ready", None, False),
                ("mihome:mock-mi-dh-01", "Dehumidifier", "MIoT", None, "ready", None, True),
                ("mihome:mock-mi-ap-01", "Bedroom Air Purifier", "MIoT", None, "unsupported", None, True),
            ],
            "melectw": [
                ("melectw:mock-ac-01", "Dining Room", "IoT Module", None, "ready", None, True),
            ],
            # A MELCloud Home account's units; heat pumps are listed, not
            # supported.
            "melec": [
                ("melec:020000b30001", "Lounge", "MELCloud Home", None, "ready", None, True),
                ("melec:mock-atw-01", "Heat Pump", "MELCloud Home", None, "unsupported", None, True),
            ],
        }[integration]
        kinds = {"020000a10006": "air_purifier", "020000a10007": "unknown",
                 "000000000000400080000000000000a2": "unknown", "mock-dh-01": "dehumidifier", "mock-ap-01": "air_purifier", "mock-erv-01": "ventilator",
                 "mock-fan-01": "fan", "mock-wm-01": "unknown", "mock-dh-02": "dehumidifier",
                 "mock-mi-fan-01": "fan", "mock-mi-dh-01": "dehumidifier", "mock-mi-ap-01": "air_purifier",
                 "00000000000000000000000000000002": "unknown",
                 "02000000e0010000000000aa": "dehumidifier", "mock-tp-0001": "air_purifier",
                 "428da1d70f16e892-3501": "air_purifier", "020000f20002-2-1": "ventilator"}
        brand = {"daikin": "Daikin", "onecta": "Daikin Onecta", "skyporthome": "Daikin SkyportHome",
                 "panasonic": "Panasonic", "hitachi": "Hitachi", "exosite": "Exosite",
                 "mhi": "Mitsubishi Heavy Industries", "echonet": "ECHONET Lite", "airzone": "Airzone",
                 "airmon": "AIRMON", "dyson": "Dyson", "mihome": "Xiaomi Home",
                 "melectw": "Mitsubishi Electric Taiwan", "melec": "Mitsubishi Electric",
                 "comfortcloud": "Panasonic Comfort Cloud", "aircloud": "Hitachi airCloud Go",
                 "kumo": "Mitsubishi Electric US/Canada"}[integration]
        out = []
        for cid, name, proto, ip, status, cred, cloud in base:
            out.append({
                "id": cid, "integration": integration, "brand": brand,
                "kind": kinds.get(cid.split(":")[1], "climate"), "name": name, "protocol": proto, "ip": ip,
                "product": DYSON.get(cid, {}).get("product"),
                "status": status, "credential": cred, "credential_ok": False,
                "reason": None if status != "unsupported" else "offline" if name == "DaikinAP00000" or integration == "mihome" else
                {"daikin": "cloud_only", "onecta": "unsupported_type", "skyporthome": "unsupported_type",
                 "melec": "unsupported_type", "airzone": "unsupported_type"}.get(integration),
                "cloud": cloud, "added": False,
            })
            if self.reduced() and integration == "daikin" and proto and proto != "DSIOT":
                out[-1].update(status="unsupported", reason="needs_full", credential=None)
        return out

    def kumo_cloud(self):
        return "kumo cloud" if self.accounts.get("kumo", {}).get("region") == "CA" else "Comfort"

    @staticmethod
    def on_account(u):
        """Whether a unit goes when its account is signed out. One reached at
        an address someone entered works without the account and stays."""
        return not (u["id"].split(":")[0] in ("melec", "kumo") and u.get("ip"))

    def unit_from(self, c):
        n = len(self.units)
        kind = c["kind"]
        dyson = DYSON.get(c["id"])
        if dyson:
            state, caps = json.loads(json.dumps(dyson["state"])), dyson["caps"]
        elif kind == "dehumidifier":
            state = {"power": True, "mode": None, "mode_name": "Continuous", "humidity": 62, "target_humidity": 55,
                     "tank_full": n % 2 == 0, "setpoint": None, "room": None, "outdoor": None, "fan": None,
                     "swing_v": False, "swing_h": False, "activity": "drying", "pm25": None, "power_w": None,
                     "features": {}}
        elif kind == "air_purifier":
            state = {"power": True, "mode": None, "mode_name": "Auto", "pm25": 12, "humidity": None,
                     "target_humidity": None, "tank_full": False, "setpoint": None, "room": None, "outdoor": None,
                     "fan": "auto", "swing_v": False, "swing_h": False, "activity": "fan", "power_w": None,
                     "features": {}}
        elif kind == "ventilator":
            state = {"power": True, "mode": None, "mode_name": "全熱交換", "fan": "2", "room": 24, "outdoor": 18,
                     "humidity": None, "target_humidity": None, "tank_full": False, "setpoint": None,
                     "swing_v": False, "swing_h": False, "activity": "fan", "pm25": None, "power_w": None,
                     "features": {}}
        elif kind == "fan":
            state = {"power": True, "mode": None, "mode_name": "自然風", "fan": "3", "room": None, "outdoor": None,
                     "humidity": None, "target_humidity": None, "tank_full": False, "setpoint": None,
                     "swing_v": False, "swing_h": True, "activity": "fan", "pm25": None, "power_w": None,
                     "features": {"nanoe": True}}
        else:
            modes = ["cool", "heat", "cool", "dry"]
            state = {"power": n != 1, "mode": modes[n % 4], "setpoint": 26 - n, "room": 27.5 - n * 0.5,
                     "outdoor": 31, "humidity": None, "target_humidity": None, "fan": ["auto", "quiet", "3"][n % 3],
                     "swing_v": False, "swing_h": False, "activity": "cooling", "pm25": None, "tank_full": False,
                     "mode_name": None, "power_w": None, "features": {"econo": False}}
            if c["protocol"] == "DSIOT":
                # Its outdoor unit meters power and energy, and keeps the
                # energy per day and month.
                state.update(power_w=820 if state["power"] else 0, energy_wh=1834600 + n * 250000,
                             energy_today_wh=2300 if state["power"] else 0, energy_month_wh=48600 - n * 9000)
        bath = c["id"].startswith("mihome:mock-mi-bath")
        mi = MIHOME_CAPS.get("bath" if bath else kind) if c["integration"] == "mihome" else None
        if bath:
            state.update(power=True, mode="heat", setpoint=40, room=24, outdoor=None, humidity=71, fan="2",
                         activity="heating", features={"buzzer": True})
        elif mi:
            state.update(mode_name=mi["mode_names"][0], features={})
        slug = "".join(ch if ch.isalnum() else "_" for ch in c["name"].lower()) if c["name"].isascii() else "unit%d" % (n + 1)
        if c.get("reason") == "needs_full":
            # A stored unit a reduced bridge doesn't run: kept, not polled.
            return {"id": c["id"], "integration": c["integration"], "name": c["name"], "brand": c["brand"],
                    "kind": kind, "protocol": c["protocol"], "cloud": c["cloud"], "supported": False,
                    "reason": "needs_full", "health": "unknown", "last_ok": None, "errors_today": 0, "state": None,
                    "ip": c["ip"], "mac": None, "firmware": None, "last_error": None,
                    "mqtt_topic": "%s/%s" % (self.mqtt_topic(), slug)}
        return {
            "caps": caps if dyson else mi or INTEG_CAPS.get(c["integration"]), "show": {},
            "product": dyson["product"] if dyson else None, "model": dyson["model"] if dyson else MODELS.get(kind, ""),
            "cool_air": bath or bool(dyson) and kind == "climate", "bath": bath,
            "id": c["id"], "integration": c["integration"], "name": c["name"], "brand": c["brand"], "kind": kind,
            "protocol": c["protocol"], "cloud": c["cloud"], "supported": True, "reason": None, "health": "online",
            "last_ok": now() - 5 - n * 3, "errors_today": 0, "state": state,
            "ip": c["ip"], "mac": "02:00:00:a1:00:%02x" % (n + 1),
            # ECHONET Lite has no property for a firmware version.
            "firmware": None if c["integration"] == "echonet" else ["3.12.3", "1.14.48", "3.3.6"][n % 3],
            "resp_ms": 150 + n * 60, "last_error": None, "last_error_at": None,
            "mqtt_topic": "%s/%s" % (self.mqtt_topic(), slug),
            # A zone whose mode the main zone sets: by_main() fills in which.
            "zone_of": "airzone:020000f20002-1-1" if c["id"] == "airzone:020000f20002-1-2" else None,
        }

    def summary(self, u):
        self.by_main(u)
        t = now()
        last = u.get("last_ok")
        s = {k: u.get(k) for k in ("id", "name", "brand", "kind", "protocol", "cloud", "supported", "reason",
                                   "health", "errors_today", "state", "product")}
        s["cool_air"] = bool(u.get("cool_air"))
        s["bath"] = bool(u.get("bath"))
        s["updated_s"] = int(t - last) if last else None
        s["silent_s"] = int(t - (last or self.started)) if u.get("health") == "offline" else None
        if s["errors_today"] and s["health"] == "online":
            s["health"] = "errors"
        return s

    def by_main(self, u):
        """The main zone of a unit whose mode is that one's to choose, if the bridge has it."""
        main = self.unit(u["zone_of"]) if u.get("zone_of") else None
        if main and main.get("state") and u.get("state"):
            u["state"]["mode"] = main["state"]["mode"]
        return main

    def detail(self, u):
        d = self.summary(u)
        main = self.by_main(u)
        d.update({
            "ip": u.get("ip"), "mac": u.get("mac"), "firmware": u.get("firmware"),
            "model": u.get("model") or "", "mode_by": (main["name"] if main else "Living Room") if u.get("zone_of") else None,
            "mode_by_id": main["id"] if main else None,
            "integration": u.get("integration"), "updated_at": int(u["last_ok"]) if u.get("last_ok") else None,
            "resp_ms": u.get("resp_ms") if u.get("health") != "offline" else None,
            "last_error": u.get("last_error"), "last_error_s": 3600 if u.get("last_error") else None,
            "mqtt_topic": u.get("mqtt_topic"),
            "caps": {"modes": ["auto", "cool", "heat", "dry", "fan"], "mode_names": [],
                     "fan": ["auto", "quiet", "1", "2", "3", "4", "5"], "swing_v": True, "swing_h": True,
                     "room": True, "outdoor": True, "humidity": False, "setpoint_min": 18, "setpoint_max": 32,
                     "setpoint_step": 0.5, "features": ["econo"], "pm25": False},
        })
        d["caps"].update(KIND_CAPS.get(u.get("kind"), {}))
        metered = "energy_wh" in (u.get("state") or {})
        d["caps"].update(power_meter=metered, energy=metered)
        if u.get("caps"):
            d["caps"].update(u["caps"])
        if u.get("cool_only"):
            d["caps"]["modes"] = [m for m in d["caps"]["modes"] if m not in ("heat", "auto")]
        d["show"] = show_parts(u.get("kind"), d["caps"], u.get("show") or {}, self.platform)
        d["caps"].pop("show_default", None)
        # Daikin offers to mark an air conditioner as cooling only.
        if u.get("integration") == "daikin" and u.get("kind", "climate") == "climate":
            d["cool_only"] = bool(u.get("cool_only"))
        return d

    def unit(self, uid):
        for u in self.units:
            if u["id"] == uid:
                return u
        return None

    # Usage statistics (docs/usage-statistics.md): nothing leaves this mock.
    def usage_reset(self):
        pick = self.sc["usage"]
        self.usage = {"share": {"on": True, "off": False}.get(pick), "seen": pick in ("unanswered", "on", "off")}
        if pick == "again":
            self.usage["again"] = True
        self.usage_id = "1804289383.846930886" if pick in ("on", "again") else None
        self.usage_sent = int(now()) - 7200 if pick in ("on", "again") else None
        self.usage_ready_at = now() + (15 if pick == "checking" else 0)

    def usage_info(self):
        if self.sc["usage"] == "none":
            return None
        return dict(self.usage) if now() >= self.usage_ready_at else {"ready": False}

    def usage_view(self):
        groups = {}
        for u in self.units:
            if u.get("supported", True):
                g = groups.setdefault((u["integration"], u.get("kind", "climate"), u["protocol"], u.get("model") or ""), [0, 0])
                g[0] += 1
                g[1] += bool(u.get("cloud"))
        report = {
            "schema": 2, "report": "daily", "id": self.usage_id, "firmware": self.version,
            "official": self.sc["build"] == "official", "build": "esp32",
            "channel": self.channel, "edition": "reduced" if self.reduced() else "full", "psram": not self.reduced(),
            "platform": self.home_app() or "none", "paired": self.controllers() > 0, "mqtt": self.mqtt["state"] != "off",
            "uptime_h": int(now() - self.started) // 3600,
            "restarts": {"power": 0, "planned": 1 if self.usage["share"] else 0, "rollback": 0, "low_voltage": 0,
                         "crash": 1 if self.usage["share"] else 0, "watchdog": 0, "other": 0},
            "crash_after_h": 30 if self.usage["share"] else None,
            "crash_at": "4201848e 42018a10 4201b0c4" if self.usage["share"] and self.sc["build"] == "official" else None,
            "units": sum(g[0] for g in groups.values()),
            "groups": [{"brand": b, "kind": k, "protocol": p or None, "model": m or None, "units": n, "cloud_units": c}
                       for (b, k, p, m), (n, c) in sorted(groups.items())],
        }
        return dict(self.usage, host="kazebridge32.ctsite.cc", last_sent=self.usage_sent, report=report)

    def info(self, via, logged_in):
        ints = []
        for g in self.integrations:
            acct = None
            if g["account"]:
                a = self.accounts[g["id"]]
                # The user name only goes to a signed-in page, as on the bridge.
                acct = {"link": bool(g.get("link")), "user_label": g["account"], "state": a["state"], "user": a["user"] if logged_in else None,
                        "code": bool(g.get("code")), "keeps_password": not g.get("token_only"),
                        "cloud": bool(g.get("cloud")),
                        "units": sum(1 for u in self.units if u["integration"] == g["id"] and self.on_account(u))}
                if g.get("regions"):
                    acct.update(regions=g["regions"], region=a.get("region"))
            ints.append({"id": g["id"], "brand": g["brand"], "probe": g["probe"], "account": acct,
                         "units": sum(1 for u in self.units if u["integration"] == g["id"])})
        # After setup the bridge stays on its saved network while it tries
        # another one, and when that fails.
        joined = self.wifi["phase"] == "joined" or (self.mode == "normal" and self.net_ssid)
        usage = self.usage_info() if logged_in and via == "home" else None
        return {
            **({"usage": usage} if usage else {}),
            "name": "KazeBridge32", "bridge_id": BRIDGE_ID, "hostname": self.hostname + ".local",
            "ip": self.home_ip() if joined else None,
            "hotspot": "KazeBridge32-%s" % BRIDGE_ID if self.mode == "setup" or via == "hotspot" else None,
            "via": via,
            "version": self.version, "chip": "ESP32", "mode": self.mode, "setup_screen": self.setup_screen,
            "wifi_ssid": self.net_ssid if joined else None, "lang": self.lang, "platform": self.platform,
            "platforms": ["homekit", "matter"] if self.sc["platforms"] == "both" else ["homekit"],
            "platform_kinds": {p: PLATFORM_KINDS[p] for p in (["homekit", "matter"] if self.sc["platforms"] == "both"
                                                              else ["homekit"])},
            "platform_parts_max": {p: 8 if p == "matter" else None
                                   for p in (["homekit", "matter"] if self.sc["platforms"] == "both" else ["homekit"])},
            "admin": self.admin, "admin_set": self.admin == "set", "logged_in": logged_in, "integrations": ints,
            **({"update": self.update(), "stay": len(self.stay)} if logged_in else {}),
            "edition": "reduced" if self.reduced() else "full",
            "edition_reason": self.sc["edition"] if self.reduced() else None,
        }

    def release(self):
        """The channel's latest version and its notes."""
        ch = self.channel if self.sc["channels"] == "both" else "stable"
        if self.sc["update"] == "latest" and ch == "stable":
            return self.version, []
        return RELEASES[ch]

    def update(self):
        """The version the last look found, when it can be installed as an update."""
        latest = self.release()[0]
        found = self.looked and version_key(latest) > version_key(self.version)
        return latest if found else None

    def finish(self, why):
        self.mode = "normal"
        self.log("I", "http", "setup finished (%s)" % why)
        self.log("I", "wifi", "setup hotspot turns off in 300 s")

    # The firmware ends setup by itself once a controller pairs.
    def auto_finish(self):
        if self.mode == "setup" and self.admin != "unset" and self.controllers() > 0:
            self.finish("a controller paired")

    def paired_yet(self):
        return not (self.unpaired or not self.platform_running or self.paired_at is None or now() < self.paired_at)

    # The platform chosen, or None before a choice and while turned off.
    def home_app(self):
        return None if self.platform == "off" else self.platform

    def fabrics(self):
        if self.platform != "matter" or not self.paired_yet():
            return []
        return [f for f in FABRICS[:3 if self.mode == "normal" else 2] if f["id"] not in self.fabrics_gone]

    # HomeKit controllers, or Matter ecosystems: Apple's two fabrics count
    # as one while both are there (kb_matter's ecosystems()).
    def controllers(self):
        if self.platform == "matter":
            fs = self.fabrics()
            apple = any(f["vendor_id"] == 0x1349 for f in fs)
            return len([f for f in fs if not (apple and f["vendor_id"] == 0x1384)])
        if not self.paired_yet():
            return 0
        return 2 if self.mode == "normal" else 1

    def bridge_summary(self):
        return {
            "version": self.version, "uptime_s": int(now() - self.started), "rssi": -58 - random.randint(0, 3),
            "rssi_level": "good", "heap_free": 184320 - random.randint(0, 4096), "heap_min": 144384, "heap_total": 307200,
            "platform": self.platform, "controllers": self.controllers(),
            "mqtt": self.mqtt["state"] if self.mqtt["enabled"] else "off", "hotspot": self.mode == "setup",
        }

    def log(self, lv, tag, msg):
        with self.lock:
            self.seq += 1
            t = time.localtime()
            line = {"seq": self.seq, "t": time.strftime("%H:%M:%S", t), "lv": lv, "tag": tag, "msg": msg}
            self.logs.insert(0, line)
            del self.logs[400:]
        self.emit(dict(line, type="log"))

    # ---- WebSocket fan-out ------------------------------------------------

    def emit(self, event):
        data = json.dumps(event, ensure_ascii=False).encode("utf-8")
        frame = ws_frame(data)
        for c in list(self.ws):
            try:
                with c[1]:
                    c[0].sendall(frame)
            except OSError:
                self.drop_ws(c)

    def drop_ws(self, c):
        try:
            self.ws.remove(c)
        except ValueError:
            pass
        # close() alone leaves the connection open while the handler's rfile
        # and wfile still hold the socket, so the page would keep a silent
        # WebSocket across a restart. shutdown() ends it for all of them and
        # wakes the handler's blocked read.
        try:
            c[0].shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            c[0].close()
        except OSError:
            pass

    # ---- simulated restarts -------------------------------------------------

    def restart(self, reason, then=None, down_s=4):
        """Goes away for a few seconds like a real restart, then comes back."""
        def run():
            time.sleep(0.5)
            with self.lock:
                self.down_until = now() + down_s
                for c in list(self.ws):
                    self.drop_ws(c)
            time.sleep(down_s)
            with self.lock:
                if self.sc["sessions"] == "drop":
                    self.sessions = {}
                self.started = now()
                self.boot_count += 1
                self.restart_reason = reason
                if then:
                    then()
                # A chosen platform starts at boot, before anything else.
                self.platform_running = bool(self.home_app())
            self.log("I", "boot", "KazeBridge32 %s (mock), ESP32, restart reason: %s" % (self.version, reason))
        threading.Thread(target=run, daemon=True).start()

    def is_down(self):
        return now() < self.down_until

    # ---- background activity ---------------------------------------------------

    def ticker(self):
        n = 0
        while True:
            time.sleep(1)
            n += 1
            if self.is_down():
                continue
            if n % 4 == 0 and self.units:
                with self.lock:
                    live = [u for u in self.units if u.get("supported") and u.get("health") != "offline"]
                    if live:
                        u = random.choice(live)
                        u["last_ok"] = now()
                        if u["state"] and u["state"].get("room") is not None:
                            u["state"]["room"] = round(u["state"]["room"] + random.choice([-0.5, 0, 0.5]), 1)
                        if u["state"] and "energy_wh" in u["state"]:
                            st = u["state"]
                            st["power_w"] = random.randrange(600, 1000, 10) if st["power"] else 0
                            if st["power"] and random.random() < 0.3:
                                for k in ("energy_wh", "energy_today_wh", "energy_month_wh"):
                                    st[k] += 100
                        u["resp_ms"] = random.randint(120, 700)
                        ev = {"type": "unit", "unit": self.summary(u)}
                if live:
                    self.emit(ev)
                    self.log("I", "poll", "%-8s %s ok %d ms" % (u["name"][:8], u["protocol"] or "-", u["resp_ms"]))
            if n % 13 == 0 and self.units:
                self.log("W", "http", "bedroom HTTP 429, retry in 2 s")
            if n % 10 == 0:
                b = self.bridge_summary()
                self.emit({"type": "bridge", "heap_free": b["heap_free"], "heap_min": b["heap_min"],
                           "rssi": b["rssi"], "uptime_s": b["uptime_s"]})


def ws_frame(data, opcode=0x1):
    n = len(data)
    if n < 126:
        head = struct.pack("!BB", 0x80 | opcode, n)
    elif n < 65536:
        head = struct.pack("!BBH", 0x80 | opcode, 126, n)
    else:
        head = struct.pack("!BBQ", 0x80 | opcode, 127, n)
    return head + data


HOST_RE = re.compile(r"^[A-Za-z0-9]([A-Za-z0-9-]{0,30}[A-Za-z0-9])?$")
RULE_RE = re.compile(r"^[A-Za-z0-9<>+\-,.:/]{1,63}$")


def valid_rule(rule):
    return isinstance(rule, str) and bool(RULE_RE.match(rule))


def rule_offset(rule):
    """The standard offset of a POSIX TZ rule, in minutes east."""
    m = re.match(r"^(?:<[^>]*>|[A-Za-z]+)([+-]?)(\d+)(?::(\d+))?", rule)
    if not m:
        return 0
    v = int(m.group(2)) * 60 + int(m.group(3) or 0)
    return v if m.group(1) == "-" else -v


def ip4(s):
    parts = s.split(".") if isinstance(s, str) else []
    if len(parts) != 4 or not all(p.isdigit() and len(p) <= 3 and int(p) <= 255 for p in parts):
        return None
    return int.from_bytes(bytes(int(p) for p in parts), "big")


def bad_ipv4(v):
    """The bridge's checks of a static address (docs/http-api.md#network)."""
    a, m, g = ip4(v.get("ip")), ip4(v.get("netmask")), ip4(v.get("gateway"))
    dns = v.get("dns") or ""
    if a is None or m is None or g is None or (dns and ip4(dns) is None):
        return True
    inv = ~m & 0xFFFFFFFF
    if m == 0 or (inv + 1) & inv:
        return True
    host = a & inv
    if host in (0, inv) or (g & m) != (a & m):
        return True
    return (a ^ HOTSPOT_NET[0]) & m & HOTSPOT_NET[1] == 0


def later(s, fn):
    t = threading.Timer(s, fn)
    t.daemon = True
    t.start()


# What units of the other kinds offer, over the climate caps in detail().
# Their mode names are the device's own words, as the bridge reports them.
KIND_CAPS = {
    "dehumidifier": {"modes": [], "mode_names": ["Continuous", "Auto", "Laundry"], "fan": [], "swing_v": False,
                     "room": False, "outdoor": False, "humidity": True, "features": [],
                     "target_humidity_min": 40, "target_humidity_max": 70, "target_humidity_step": 5},
    "air_purifier": {"modes": [], "mode_names": ["Auto", "Turbo", "Sleep"], "fan": ["auto", "1", "2", "3"],
                     "swing_v": False, "room": False, "outdoor": False, "features": [], "pm25": True},
    "ventilator": {"modes": [], "mode_names": ["全熱交換", "普通換氣"], "fan": ["1", "2", "3"], "swing_v": False,
                   "features": []},
    "fan": {"modes": [], "mode_names": ["一般", "自然風", "睡眠風"], "fan": ["1", "2", "3", "4", "5"],
            "swing_v": False, "swing_h": True, "room": False, "outdoor": False, "features": ["nanoe"]},
}
# What a brand's climate units offer instead: Eolia's fan levels, whole
# degrees and no horizontal swing; an Airzone zone's three speeds.
INTEG_CAPS = {
    "echonet": {"fan": ["auto", "quiet", "1", "2", "3", "4"], "swing_h": False, "humidity": True,
                "setpoint_min": 16, "setpoint_max": 30, "setpoint_step": 1},
    "airzone": {"fan": ["auto", "1", "2", "3"], "swing_v": False, "swing_h": False, "outdoor": False,
                "humidity": True, "features": [], "setpoint_min": 15, "setpoint_max": 30},
}
# Xiaomi Home's kinds name their modes in English, as the specifications do.
MIHOME_CAPS = {
    # A bathroom heater: "cool" moves air, "dry" dries the room, "fan" draws its air out.
    "bath": {"modes": ["cool", "heat", "dry", "fan"], "fan": ["1", "2"], "swing_v": True, "swing_h": False,
             "room": True, "outdoor": False, "humidity": True, "setpoint_min": 25, "setpoint_max": 45,
             "setpoint_step": 1, "features": ["buzzer"]},
    "fan": {"mode_names": ["Straight Wind", "Natural Wind", "Sleep"], "fan": ["1", "2", "3", "4"], "features": []},
    "dehumidifier": {"mode_names": ["Smart", "Sleep", "Clothes Drying"]},
}
ACTIVITY = {"cool": "cooling", "heat": "heating", "auto": "cooling", "dry": "drying", "fan": "fan"}

# The countries Dyson's sign-in offers, as kb_int_dyson declares them.
DYSON_REGIONS = ("AE,AT,AU,BE,CA,CH,CZ,DE,DK,ES,FI,FR,GB,HK,HR,HU,ID,IE,IL,IN,IT,JP,KR,LT,MX,MY,NL,NO,NZ,PH,PL,PT,RO,"
                 "SA,SE,SG,SI,TH,TR,TW,US").split(",")

# Dyson units as the bridge shows them: ten fan levels, the air readings,
# night mode, focused airflow and continuous monitoring.
DYSON_FAN = ["auto"] + [str(n) for n in range(1, 11)]
DYSON = {
    "dyson:mock-tp-0001": {
        "product": "Purifier Cool", "model": "TP04",
        "state": {"power": True, "mode": None, "mode_name": None, "setpoint": None, "room": 24.6, "outdoor": None,
                  "humidity": 58, "target_humidity": None, "fan": "auto", "swing_v": False, "swing_h": True,
                  "activity": "fan", "pm25": 9, "pm10": 6, "voc": 0.4, "no2": 1.1, "hcho": 0.002,
                  "tank_full": False, "power_w": None, "features": {"night": False, "focus": True, "monitor": True}},
        "caps": {"modes": [], "mode_names": [], "fan": DYSON_FAN, "swing_v": False, "swing_h": True, "room": True,
                 "outdoor": False, "humidity": True, "features": ["night", "focus", "monitor"], "pm25": True,
                 "pm10": True, "voc": True, "no2": True, "hcho": True, "show_default": ["temp", "humidity", "air"]},
    },
    "dyson:mock-hp-0002": {
        "product": "Purifier Hot+Cool", "model": "HP04",
        "state": {"power": True, "mode": "heat", "mode_name": None, "setpoint": 22, "room": 20.5, "outdoor": None,
                  "humidity": 46, "target_humidity": None, "fan": "4", "swing_v": False, "swing_h": False,
                  "activity": "heating", "pm25": 5, "pm10": 3, "voc": 0.2, "no2": 0.6, "tank_full": False,
                  "power_w": None, "features": {"night": False, "focus": False, "monitor": False}},
        "caps": {"modes": ["heat", "cool"], "mode_names": [], "fan": DYSON_FAN, "swing_v": False, "swing_h": True,
                 "room": True, "outdoor": False, "humidity": True, "setpoint_min": 1, "setpoint_max": 37,
                 "setpoint_step": 1, "features": ["night", "focus", "monitor"], "pm25": True, "pm10": True,
                 "voc": True, "no2": True, "hcho": False, "show_default": ["humidity", "air"]},
    },
}


# The parts a home app may show beside a unit, as kb_show_available and
# kb_show_effective decide them: {"air": true, "humidity": false}.
def show_parts(kind, caps, chosen, platform=None):
    # Matter shows only the outdoor temperature, and only once turned on.
    if platform == "matter":
        return {"outdoor": chosen.get("outdoor") is True} if caps.get("outdoor") else {}
    has = []
    if caps.get("outdoor"):
        has.append("outdoor")
    if caps.get("room") and kind != "climate":
        has.append("temp")
    if caps.get("humidity") and kind != "dehumidifier":
        has.append("humidity")
    if any(caps.get(k) for k in ("pm25", "pm10", "voc", "no2", "hcho")):
        has.append("air")
    has += [f for f in ("night", "focus", "monitor") if f in (caps.get("features") or [])]
    default = caps.get("show_default")
    if default is None:
        default = {"climate": ["outdoor"], "fan": ["outdoor", "temp"], "ventilator": ["outdoor", "temp"],
                   "air_purifier": ["air"]}.get(kind, [])
    return {k: chosen.get(k, k in default) for k in has}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "KazeBridge32-mock"
    sys_version = ""

    def log_message(self, fmt, *args):
        if self.server.verbose:
            sys.stderr.write("%s %s\n" % (self.address_string(), fmt % args))

    @property
    def b(self):
        return self.server.bridge

    # ---- plumbing ----------------------------------------------------------

    def via(self):
        v = self.b.sc["via"]
        if v != "auto":
            return v
        host = (self.headers.get("Host") or "").split(":")[0]
        return "hotspot" if host == "localhost" else "home"

    def cookie(self):
        cookie = self.headers.get("Cookie") or ""
        for part in cookie.split(";"):
            k, _, v = part.strip().partition("=")
            if k == "kb_session" and v in self.b.sessions:
                self.b.sessions[v] = now()
                return v
            if k == "kb_session" and v in self.b.stay:
                return v
        return None

    def session(self):
        """Whether the request counts as signed in: a session cookie, or,
        without a password, any request from the home network."""
        if self.b.admin == "declined":
            return self.via() == "home"
        return self.cookie() is not None

    def body(self):
        # Read once in route(), so an early error answer never leaves the
        # body in the connection for the next request to trip over.
        return self._body

    def json_body(self):
        try:
            return json.loads(self.body() or b"{}")
        except ValueError:
            return None

    def send(self, code, data=None, ctype="application/json", headers=None):
        if isinstance(data, (dict, list)):
            raw = json.dumps(data, ensure_ascii=False).encode("utf-8")
        elif isinstance(data, str):
            raw = data.encode("utf-8")
        else:
            raw = data or b""
        self.send_response(code)
        self.send_header("Content-Type", ctype + ("; charset=utf-8" if ctype.startswith(("application/json", "text/")) else ""))
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        for k, v in (headers or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(raw)

    def err(self, code, error, **extra):
        d = {"error": error}
        d.update(extra)
        self.send(code, d)

    def page(self):
        self.server.rebuild_if_changed()
        raw = (DIST / "index.html.gz").read_bytes()
        self.send(200, raw, "text/html", {"Content-Encoding": "gzip"})

    # ---- dispatch ----------------------------------------------------------

    def do_HEAD(self):
        self.do_GET()

    def do_GET(self):
        self.route("GET")

    def do_POST(self):
        self.route("POST")

    def do_PUT(self):
        self.route("PUT")

    def do_PATCH(self):
        self.route("PATCH")

    def do_DELETE(self):
        self.route("DELETE")

    def do_OPTIONS(self):
        self.send(204, b"", headers={"Access-Control-Allow-Origin": "*"})

    def route(self, method):
        url = urlsplit(self.path)
        path = url.path
        self._query = parse_qs(url.query)
        n = int(self.headers.get("Content-Length") or 0)
        self._body = self.rfile.read(n) if n > 0 else b""
        if self.b.is_down() and not path.startswith("/api/mock"):
            # Act like a bridge that is restarting: no answer at all.
            self.close_connection = True
            try:
                self.connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            return
        if path == "/mock-sign-in":
            return self.sign_in_page(url.query)
        if not path.startswith("/api/"):
            return self.page()
        if path.startswith("/api/mock"):
            return self.mock(method, path, url.query)
        if method != "GET" and self.headers.get("X-KazeBridge") != "1":
            return self.err(403, "csrf")
        if path.startswith("/api/pairing/") and method == "DELETE":
            return self.delete_pairing_one(unquote(path[len("/api/pairing/"):]))
        if path.startswith("/api/accounts/") and path.endswith("/link"):
            return self.account_link(method, unquote(path[len("/api/accounts/"):-len("/link")]))
        if path.startswith("/api/accounts/") and method in ("POST", "PUT", "DELETE"):
            return self.account(method, unquote(path[len("/api/accounts/"):]))
        parts = [unquote(p) for p in path[len("/api/"):].split("/")]
        name = "api_" + "_".join(p for p in parts if p and ":" not in p).replace("-", "_")
        args = [p for p in parts if ":" in p]
        fn = getattr(self, "%s_%s" % (method.lower(), name), None)
        if fn is None:
            return self.err(404, "not_found")
        return fn(*args)

    # Access rules (docs/http-api.md#access-rules), as in kb_web_api.c:
    #   hotspot         the Wi-Fi endpoints: hotspot clients in setup; a session
    #                   from either side after setup (Change Network)
    #   setup           setup mode only: a hotspot client or a session
    #   setup_open      open in setup mode (language, clock); a session after setup
    #   setup_or_admin  a session (setup steps that also work after setup)
    #   admin           a session
    def need(self, kind):
        b, via = self.b, self.via()
        b.auto_finish()
        if kind == "hotspot":
            if b.mode == "setup" and via != "hotspot":
                self.err(403, "hotspot_only")
                return False
            if b.mode != "setup" and not self.session():
                self.err(401, "login_required")
                return False
            return True
        if kind == "setup":
            if b.mode != "setup":
                self.err(403, "setup_finished")
                return False
            if via != "hotspot" and not self.session():
                self.err(401, "login_required")
                return False
            return True
        if kind == "setup_open":
            if b.mode == "setup":
                return True
            kind = "admin"
        if kind == "setup_or_admin":
            kind = "admin"
        if kind == "admin":
            # Admin endpoints need a session in setup mode too.
            if not self.session():
                self.err(401, "login_required")
                return False
            return True
        return True

    # ---- mock control --------------------------------------------------------

    def mock(self, method, path, query):
        b = self.b
        if path == "/api/mock/reset":
            with b.lock:
                b.reset()
            return self.send(200, {"scenario": b.sc, "reset": True})
        changes = {}
        if method == "GET":
            changes = {k: v[-1] for k, v in parse_qs(query).items()}
        elif method == "POST":
            changes = self.json_body() or {}
        bad = {k: v for k, v in changes.items() if k not in SCENARIOS or v not in SCENARIOS[k][0]}
        if bad:
            return self.send(400, {"error": "bad_scenario", "bad": bad,
                                   "choices": {k: v[0] for k, v in SCENARIOS.items()}})
        with b.lock:
            b.sc.update(changes)
            if {"mode", "admin", "integrations", "platforms", "homeapp"} & set(changes):
                b.reset()
            elif "usage" in changes:
                b.usage_reset()
            if {"look", "update", "channels"} & set(changes):
                b.looked = b.sc["look"] == "done"
                b.emit(dict(b.ota, type="ota", update=b.update()))
        print("mock: scenario %s" % fmt_scenario(b.sc))
        return self.send(200, {"scenario": b.sc, "choices": {k: v[0] for k, v in SCENARIOS.items()}})

    # ---- common ---------------------------------------------------------------

    def get_api_info(self):
        self.b.auto_finish()
        sid = self.cookie()
        self.send(200, self.b.info(self.via(), self.session()), headers=self.stay_cookie(sid) if sid in self.b.stay else None)

    def get_api_reach(self):
        b, via = self.b, self.via()
        # Pretend the phone needs a few seconds to switch networks.
        if via == "home" and b.mode == "setup" and now() - b.joined_at < 6:
            via = "hotspot"
        self.send(200, {"via": via, "product": "KazeBridge32", "name": b.hostname, "version": b.version},
                  headers={"Access-Control-Allow-Origin": "*"})

    def get_api_lang(self):
        self.send(200, {"lang": self.b.lang})

    def put_api_time(self):
        if not self.need("setup_open"):
            return
        d = self.json_body()
        if d is None:
            return self.err(400, "bad_request")
        tz = d.get("tz_offset_min")
        # The zone is taken only while the time zone is automatic.
        if self.b.tz["auto"] and isinstance(tz, int) and -840 <= tz <= 840:
            self.b.tz["offset_min"] = tz
            if valid_rule(d.get("tz_rule")) and isinstance(d.get("tz_name"), str):
                self.b.tz.update(name=d["tz_name"][:63], rule=d["tz_rule"])
        self.send(200, {})

    def put_api_lang(self):
        if self.b.mode == "normal" and not self.session():
            return self.err(401, "login_required")
        d = self.json_body()
        # Any well-formed code, like the firmware (kb_settings_lang_valid).
        lang = d.get("lang") if d is not None else 0
        if not (lang is None or (isinstance(lang, str) and i18n.CODE_RE.match(lang)
                                 and len(lang) <= i18n.CODE_MAX)):
            return self.err(400, "bad_request")
        self.b.lang = d["lang"]
        self.send(200, {"lang": self.b.lang})

    # ---- WebSocket ---------------------------------------------------------

    def get_api_ws(self):
        b = self.b
        if not (b.mode == "setup" and self.via() == "hotspot") and not self.session():
            return self.err(401, "login_required")
        if b.sc["ws"] == "off":
            return self.err(503, "busy")
        key = self.headers.get("Sec-WebSocket-Key")
        if not key or "websocket" not in (self.headers.get("Upgrade") or "").lower():
            return self.err(400, "bad_request")
        accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
        self.send_response(101, "Switching Protocols")
        self.send_header("Upgrade", "websocket")
        self.send_header("Connection", "Upgrade")
        self.send_header("Sec-WebSocket-Accept", accept)
        self.end_headers()
        self.wfile.flush()
        sock = self.connection
        client = (sock, threading.Lock())
        with client[1]:
            sock.sendall(ws_frame(json.dumps({"type": "hello", "seq": b.seq, "update": b.update()}).encode()))
        b.ws.append(client)
        try:
            while True:
                head = self.rfile.read(2)
                if len(head) < 2:
                    break
                op, ln = head[0] & 0x0F, head[1] & 0x7F
                if ln == 126:
                    ln = struct.unpack("!H", self.rfile.read(2))[0]
                elif ln == 127:
                    ln = struct.unpack("!Q", self.rfile.read(8))[0]
                mask = self.rfile.read(4) if head[1] & 0x80 else b""
                self.rfile.read(ln)
                if op == 0x8:
                    with client[1]:
                        sock.sendall(ws_frame(b"", 0x8))
                    break
                if op == 0x9:
                    with client[1]:
                        sock.sendall(ws_frame(b"", 0xA))
        except OSError:
            pass
        b.drop_ws(client)
        self.close_connection = True

    # ---- Wi-Fi (hotspot) --------------------------------------------------------

    def post_api_wifi_scan(self):
        if not self.need("hotspot"):
            return
        b = self.b
        b.scan["scanning"] = True

        def done():
            nets = [dict(n, rssi=n["rssi"] - random.randint(0, 3)) for n in NETWORKS]
            b.scan = {"scanning": False, "networks": nets}
        later(1.6, done)
        self.send(202, {})

    def get_api_wifi_scan(self):
        if self.need("hotspot"):
            self.send(200, self.b.scan)

    def post_api_wifi_connect(self):
        if not self.need("hotspot"):
            return
        d = self.json_body()
        if not d or not d.get("ssid"):
            return self.err(400, "bad_request")
        b, outcome = self.b, self.b.sc["wifi"]
        change = b.mode == "normal"
        if change:
            # Change Network: the bridge leaves the saved network for a few
            # seconds; "wrongpass" fails, anything else joins.
            outcome = "wrong_password" if d.get("password") == "wrongpass" else "ok"
            b.down_until = now() + 3
        b.wifi = {"phase": "joining", "error": None, "ssid": d["ssid"], "ip": None, "hostname": b.hostname + ".local"}
        b.log("I", "wifi", "joining %s" % d["ssid"])

        def ev():
            w = b.wifi
            b.emit({"type": "wifi", "phase": w["phase"], "error": w["error"], "ssid": w["ssid"], "ip": w["ip"]})

        def step1():
            if outcome in ("wrong_password", "not_found"):
                b.wifi.update(phase="failed", error=outcome)
                b.log("W", "wifi", "join failed: %s" % outcome)
                if change:
                    b.log("I", "wifi", "back on %s" % b.net_ssid)
            else:
                b.wifi.update(phase="dhcp")
                later(1.4, step2)
            ev()

        def step2():
            if outcome == "no_ip":
                b.wifi.update(phase="failed", error="no_ip")
                b.log("W", "wifi", "no DHCP lease after 30 s")
            else:
                b.wifi.update(phase="joined", ip=b.home_ip())
                b.joined_at = now()
                if change and b.net_ssid != b.wifi["ssid"]:
                    # A static address belongs to the network it was saved on.
                    b.ipv4 = {"mode": "dhcp", "ip": "", "netmask": "", "gateway": "", "dns": ""}
                b.net_ssid = b.wifi["ssid"]
                b.log("I", "wifi", "got IP %s, RSSI -58 dBm" % b.home_ip())
            ev()
        later(1.8, step1)
        self.send(202, {})

    def get_api_wifi_status(self):
        if self.need("hotspot"):
            self.send(200, self.b.wifi)

    # ---- discovery, credentials, accounts ------------------------------------------

    def post_api_units_discover(self):
        if not self.need("setup_or_admin"):
            return
        b = self.b
        if b.disc_running:
            return self.err(409, "busy")
        b.disc_running = True
        b.probe = None
        b.disc_failed = set()
        b.log("I", "poll", "discovery started")
        found = []
        for g in b.integrations:
            if g["account"]:
                if b.accounts[g["id"]]["state"] != "connected":
                    # Dyson's are found on the network too, waiting for the account.
                    if g["id"] == "dyson":
                        found += b.all_candidates(g["id"])
                    continue
                if b.sc["devlist"] in ("empty", "failed"):
                    if b.sc["devlist"] == "failed":
                        b.disc_failed.add(g["id"])
                        b.log("W", "cloud", "%s: device list failed: HTTP 500" % g["brand"])
                    continue
            if g["id"] == "daikin" and b.sc["netsearch"] == "failed":
                b.disc_failed.add("daikin")
                b.log("W", "poll", "Daikin discovery failed: ESP_ERR_NO_MEM")
                continue
            found += b.all_candidates(g["id"])
        known = {c["id"]: c for c in b.candidates}
        b.candidates = [c for c in b.candidates if c["id"] not in {f["id"] for f in found}]
        b.emit({"type": "discovery", "running": True})

        def add(i):
            with b.lock:
                if i < len(found):
                    c = known.get(found[i]["id"], found[i])
                    c["added"] = b.unit(c["id"]) is not None
                    b.candidates.append(c)
                    later(0.5, lambda: add(i + 1))
                else:
                    b.disc_running = False
                    b.log("I", "poll", "discovery finished, %d found" % len(b.candidates))
            b.emit({"type": "discovery", "running": b.disc_running})
        later(1.2, lambda: add(0))
        self.send(202, {})

    def get_api_units_discovered(self):
        if self.need("setup_or_admin"):
            b = self.b
            for c in b.candidates:
                c["added"] = b.unit(c["id"]) is not None
            # A device that only the other integration can control is listed there.
            ready = {c["id"].split(":")[1] for c in b.candidates if c["status"] == "ready"}
            listed = [c for c in b.candidates if c["status"] != "unsupported" or c["id"].split(":")[1] not in ready]
            self.send(200, {"running": b.disc_running, "candidates": listed,
                            "failed": sorted(b.disc_failed), "probe": b.probe})

    def post_api_units_probe(self):
        if not self.need("setup_or_admin"):
            return
        d = self.json_body() or {}
        b = self.b
        g = next((g for g in b.integrations if g["id"] == d.get("integration")), None)
        if not g or not g["probe"] or not d.get("address"):
            return self.err(400, "bad_request")
        if b.disc_running:
            return self.err(409, "busy")
        b.disc_running = True
        b.probe = {"integration": g["id"], "address": d["address"][:63], "result": "running"}

        def done():
            with b.lock:
                if b.sc["probe"] == "found":
                    n = len(b.candidates) + 1
                    c = {
                        "id": "daikin:0200009%05d" % n, "integration": "daikin", "brand": "Daikin", "kind": "climate",
                        "name": "Unit at %s" % d["address"], "protocol": "SkyFi", "ip": d["address"],
                        "status": "unsupported" if b.reduced() else "needs_credential", "credential": {"type": "password"},
                        "credential_ok": False, "reason": "needs_full" if b.reduced() else None,
                        "cloud": False, "added": False}
                    if g["id"] == "mhi":
                        # A WF-RAC module, named as discovery names one.
                        mac = "020000b2%04d" % n
                        c.update(id="mhi:" + mac, integration="mhi", brand=g["brand"], name="MHI " + mac[-4:].upper(),
                                 protocol="WF-RAC", status="ready", credential=None)
                    elif g["id"] == "echonet":
                        # Without a product code: the maker and the MAC's end.
                        mac = "020000d2%04d" % n
                        c.update(id="echonet:0b1c%s-3001" % mac, integration="echonet",
                                 brand=g["brand"], name="Panasonic " + mac[-4:].upper(), protocol="ECHONET Lite",
                                 status="ready", credential=None)
                    elif g["id"] == "airzone":
                        mac = "020000f3%04d" % n
                        c.update(id="airzone:%s-1-1" % mac, integration="airzone", brand=g["brand"],
                                 name="Aidoo Pro " + mac[-4:].upper(), protocol="Local API", status="ready",
                                 credential=None)
                    elif g["id"] == "melec":
                        # An interface has no name: the brand and the MAC's end.
                        mac = "020000b3%04d" % n
                        c.update(id="melec:" + mac, integration="melec", brand=g["brand"],
                                 name="Mitsubishi " + mac[-4:].upper(), protocol="Wi-Fi Interface",
                                 status="ready", credential=None)
                    elif g["id"] == "kumo":
                        # Only the account tells which unit an adapter is. A
                        # sign-in after this finds the unit at the address.
                        b.kumo_ip = d["address"]
                        if b.accounts["kumo"]["state"] == "connected":
                            c = b.all_candidates("kumo")[0]
                            u = b.unit(c["id"])
                            if u:
                                u.update(protocol=c["protocol"], cloud=False, ip=c["ip"])
                                b.emit({"type": "units"})
                        else:
                            c.update(id="kumo:020000b40001", integration="kumo", brand=g["brand"], name="Mitsubishi 0001",
                                     protocol="Kumo", credential={"type": "account"})
                        b.candidates = [x for x in b.candidates if x["id"] != c["id"]]
                    b.candidates.append(c)
                if b.sc["probe"] in ("found", "not_found"):
                    b.probe = dict(b.probe, result=b.sc["probe"])
                else:
                    b.probe = dict(b.probe, result="failed", error=b.sc["probe"])
                b.disc_running = False
            b.emit({"type": "discovery", "running": b.disc_running})
        later(1.5, done)
        self.send(202, {})

    def post_api_units_credential(self, uid):
        if not self.need("setup_or_admin"):
            return
        d = self.json_body() or {}
        secret = str(d.get("secret") or "")
        time.sleep(1.2)
        b = self.b
        c = next((c for c in b.candidates if c["id"] == uid), None)
        if not c:
            return self.err(404, "not_found")
        outcome = b.sc["credential"]
        if len(set(secret)) == 1:
            outcome = "rejected"
        if outcome == "rejected":
            b.log("W", "http", "%s: adapter answered 403 to the key" % c["name"])
            return self.err(403, "credential_rejected")
        if outcome != "ok":
            return self.err(*{"unreachable": (504, "unreachable"), "tls_failed": (502, "tls_failed"), "busy": (409, "busy")}[outcome])
        c["credential_ok"] = True
        c["status"] = "ready"
        b.log("I", "http", "%s: key accepted" % c["name"])
        self.send(200, {})

    def put_api_units(self):
        if not self.need("setup_or_admin"):
            return
        d = self.json_body() or {}
        b = self.b
        added = missing = limited = full = 0
        with b.lock:
            for uid in d.get("ids") or []:
                if b.unit(uid):
                    continue
                c = next((c for c in b.candidates if c["id"] == uid), None)
                gid = uid.split(":")[0]
                if c and c["status"] == "ready" and gid in KEEPS_TLS and not b.integration_units(gid) \
                        and not b.tls_keep_fits(gid):
                    # Its first unit would keep the account's connection open.
                    limited += 1
                    b.log("W", "poll", "%s not added: the connection limit is reached" % uid)
                    continue
                if c and c["status"] == "ready" and b.sc["room"] == "one" and added:
                    full += 1
                    b.log("W", "poll", "Unit limit reached; %s not added" % uid)
                    continue
                if c and c["status"] == "ready":
                    b.units.append(b.unit_from(c))
                    c["added"] = True
                    added += 1
                    b.log("I", "poll", "added %s (%s)" % (c["name"], c["protocol"] or "cloud"))
                else:
                    missing += 1
        if added:
            b.emit({"type": "units"})
        why = "unit_limit" if full else "connection_limit" if limited else "not_found" if missing else None
        if why and not added:
            return self.err(404 if why == "not_found" else 409, why)
        self.send(200, dict({"added": added}, **({"error": why} if why else {})))

    # /api/accounts/{integration}: the generic router only knows unit IDs.
    def account(self, method, gid):
        if not self.need("setup_or_admin"):
            return
        b = self.b
        if gid not in b.accounts:
            return self.err(404, "not_found")
        a = b.accounts[gid]
        if method == "DELETE":
            a.update(state="none", user=None, region=None)
            # As the bridge does: the account's devices go with it, and so
            # leave HomeKit, Matter and MQTT.
            gone = [u for u in b.units if u["id"].split(":")[0] == gid and b.on_account(u)]
            for u in gone:
                b.units.remove(u)
            b.candidates = [c for c in b.candidates if c["integration"] != gid]
            b.log("I", "cloud", "%s account: signed out; %d device(s) removed" % (gid, len(gone)))
            b.emit({"type": "account", "integration": gid, "state": "none"})
            if gone:
                b.emit({"type": "units"})
            b.emit({"type": "discovery", "running": b.disc_running})
            return self.send(200, {"removed": len(gone)})
        d = self.json_body() or {}
        regions = next((g.get("regions") for g in b.integrations if g["id"] == gid), None)
        if method == "PUT" or gid == "mihome":
            # The region of an account signed in to on the service's page.
            if method != "PUT" or gid != "mihome" or d.get("region") not in regions + [""]:
                return self.err(400, "bad_request")
            if a["state"] == "none":
                return self.err(404, "not_found")
            a["region"] = d["region"] or None
            self.list_account(gid)
            return self.send(200, {})
        if (d.get("region") not in regions) if regions else d.get("region"):
            return self.err(400, "bad_request")
        # One account per brand: another one waits until this is signed out.
        if a.get("user") and a["user"].lower() != str(d.get("user") or "").lower():
            b.log("W", "cloud", "%s account: another account is signed in; sign it out first" % gid)
            return self.err(409, "other_account")
        if gid in KEEPS_TLS and not b.tls_keep_fits(gid):
            b.log("W", "cloud", "%s account: not signed in, the connection limit is reached" % gid)
            return self.err(409, "connection_limit")
        code_step = any(g["id"] == gid and g.get("code") for g in b.integrations)
        if code_step and not d.get("code"):
            # The first step: the service emails a code.
            time.sleep(1.0)
            if b.sc["account"] == "unreachable":
                return self.err(504, "unreachable")
            b.log("I", "cloud", "%s account: the service sent a code" % gid)
            return self.send(202, {"step": "code", "from": "email"})
        if b.sc["account"] in ("code_app", "code_sms") and not code_step and not d.get("code"):
            # A brand that asks only some accounts for a code.
            time.sleep(1.0)
            b.log("I", "cloud", "%s account: a code is needed" % gid)
            return self.send(202, {"step": "code", "from": b.sc["account"][5:]})
        a.update(state="connecting")
        b.emit({"type": "account", "integration": gid, "state": "connecting"})
        time.sleep(1.5)
        outcome = b.sc["account"]
        if outcome in ("code_app", "code_sms"):
            outcome = "ok"
        if str(d.get("code")) == "000000":
            outcome = "rejected"
        if outcome != "ok":
            a.update(state="error")
            b.emit({"type": "account", "integration": gid, "state": "error"})
            if outcome == "rejected":
                return self.err(403, "account_rejected")
            if outcome == "code_expired":
                return self.err(410, "code_expired")
            if outcome == "locked":
                return self.err(423, "account_locked")
            if outcome == "terms":
                return self.err(409, "account_terms")
            if outcome == "no_memory":
                return self.err(503, "no_memory")
            return self.err(504, "unreachable")
        a.update(state="connected", user=d.get("user") or "user@example.com")
        if regions:
            a["region"] = d["region"]
        b.log("I", "http", "%s account signed in" % gid)
        self.list_account(gid)
        b.emit({"type": "account", "integration": gid, "state": "connected"})
        self.send(200, {})

    # As the bridge does: that brand alone looks for the account's devices,
    # which arrive a moment after the sign-in answered.
    def list_account(self, gid):
        b = self.b

        def listed(ours):
            with b.lock:
                a = b.accounts[gid]
                home = "SG" if b.sc["link"] == "elsewhere" else "TW"
                if gid == "mihome" and b.sc["devlist"] == "ok" and not a.get("region"):
                    a["region"] = home
                if gid == "mihome" and a.get("region") != home:
                    if ours:
                        b.disc_running = False
                    b.emit({"type": "discovery", "running": b.disc_running})
                    return
                if b.sc["devlist"] == "failed":
                    b.disc_failed.add(gid)
                if b.sc["devlist"] in ("ok", "missing"):
                    for c in b.all_candidates(gid):
                        c["added"] = b.unit(c["id"]) is not None
                        b.candidates.append(c)
                if ours:
                    b.disc_running = False
            b.emit({"type": "discovery", "running": b.disc_running})
        with b.lock:
            ours = not b.disc_running
            b.disc_running = True
            b.candidates = [c for c in b.candidates if c["integration"] != gid]
            b.disc_failed.discard(gid)
        later(2.0, lambda: listed(ours))
        b.emit({"type": "discovery", "running": True})

    # Signing in on the service's own page: POST starts it, GET says how it
    # goes, DELETE leaves it. The page here is made up, with one button.
    def account_link(self, method, gid):
        if not self.need("setup_or_admin"):
            return
        b = self.b
        if not any(g["id"] == gid and g.get("link") for g in b.integrations):
            return self.err(404, "not_found")
        k = b.link
        if method == "DELETE":
            b.link = {"state": "none"}
            return self.send(200, {})
        if method == "POST":
            region = (self.json_body() or {}).get("region", "")
            if k["state"] in ("opening", "waiting"):
                k["region"] = region
            else:
                k = b.link = {"state": "opening", "region": region, "at": now(), "n": k.get("n", 0) + 1}
        t = now() - k.get("at", 0)
        if k["state"] == "opening" and t > (6 if b.sc["link"] == "slow" else 1):
            if b.sc["link"] == "unreachable":
                k.update(state="failed", error="unreachable")
            else:
                k["state"] = "waiting"
        if k["state"] == "waiting" and t > (15 if b.sc["link"] == "expired" else 300):
            k.update(state="failed", error="code_expired")
        out = {"state": k["state"]}
        if k["state"] == "failed":
            out["error"] = k["error"]
        if k["state"] == "waiting":
            out.update(url="http://%s/mock-sign-in?n=%d" % (self.headers.get("Host"), k["n"]), left_s=int(300 - t),
                       qr={"size": 49, "modules": fake_qr(49, k["n"])})
        self.send(202 if method == "POST" else 200, out)

    def sign_in_page(self, query):
        b = self.b
        k = b.link
        done = ""
        if "done=1" in query and k["state"] == "waiting":
            if b.sc["link"] == "rejected":
                k.update(state="failed", error="other_account")
            else:
                k["state"] = "done"
                b.accounts["mihome"].update(state="connected", user="1000000001", region=k["region"] or None)
                self.list_account("mihome")
                b.emit({"type": "account", "integration": "mihome", "state": "connected"})
            done = "<p>Done. Go back to the bridge's page.</p>"
        self.send(200, ("<!doctype html><meta name=viewport content='width=device-width'><title>Mock sign-in</title>"
                        "<body style='font:17px system-ui;padding:2em'><h1>A made-up sign-in page</h1>"
                        + (done or "<p><a href='?done=1'>Sign in</a></p>")).encode(), "text/html")

    # ---- platform and pairing ------------------------------------------------

    def put_api_platform(self):
        b = self.b
        if not self.need("setup_or_admin"):
            return
        d = self.json_body() or {}
        p = d.get("platform")
        if p not in b.info("home", True)["platforms"] + ["off"]:
            return self.err(400, "bad_request")
        if p == b.platform:
            return self.send(200, {})
        if b.mode == "setup" and not b.platform_running:
            # Only stored: the pairing screen starts it. Nothing starts for "off".
            b.platform = p
            b.log("I", "boot", "platform %s chosen" % p)
            return self.send(200, {})

        def switch():
            b.platform = p
            b.paired_at = now() + 20
            b.unpaired = False
            b.fabrics_gone = set()
        b.log("I", "boot", "switching platform to %s, restarting" % p)
        b.restart("platform_switch", switch)
        self.send(202, {})

    def post_api_platform_start(self):
        if not self.need("setup_or_admin"):
            return
        b = self.b
        if not b.home_app():
            return self.err(409, "no_platform")
        if b.platform_running:
            return self.send(200, {})
        time.sleep(1.5)
        if b.sc["platform"] == "failed":
            b.log("E", "hap" if b.platform == "homekit" else "matter", "start failed: ESP_ERR_NO_MEM")
            return self.err(500, "platform_failed")
        b.platform_running = True
        b.paired_at = now() + 12
        b.log("I", "hap" if b.platform == "homekit" else "matter", "%s started" % b.platform)
        self.send(200, {})

    def get_api_pairing(self):
        if not self.need("setup_or_admin"):
            return
        b = self.b
        if not b.home_app():
            return self.err(409, "no_platform")
        if not b.platform_running:
            return self.err(503, "not_ready")
        hk = b.platform == "homekit"
        self.send(200, {
            "platform": b.platform,
            "code": "111-22-333" if hk else "1111-222-3333",
            "setup_uri": "X-HM://0000MOCK%s" % BRIDGE_ID if hk else None,
            "qr": {"size": 25, "modules": fake_qr(25, 7 if hk else 11)},
            "factory": False,
            "paired": b.controllers() > 0,
            "controllers": b.controllers(),
            **({"pairings": b.fabrics()} if not hk else {}),
        })

    def delete_api_pairing(self):
        if not self.need("admin"):
            return
        b = self.b
        if not b.home_app():
            return self.err(409, "no_platform")
        if not b.platform_running:
            return self.err(503, "not_ready")
        restart = b.platform == "homekit"
        removed = b.controllers() if restart else len(b.fabrics())
        b.unpaired = True
        b.log("W", "hap" if restart else "matter", "removed %d pairings from the settings page" % removed)
        self.send(200, {"removed": removed, "restart": restart})
        if restart:
            b.restart("restart")

    def delete_pairing_one(self, sid):
        if not self.need("admin"):
            return
        b = self.b
        if not b.home_app():
            return self.err(409, "no_platform")
        if b.platform != "matter":
            return self.err(409, "unsupported")
        f = [f for f in b.fabrics() if str(f["id"]) == sid]
        if not f:
            return self.err(404, "not_found")
        b.fabrics_gone.add(f[0]["id"])
        b.log("W", "matter", "removed 1 of 1 fabrics from the settings page; %d left" % len(b.fabrics()))
        self.send(200, {"removed": 1, "restart": False})

    def put_api_setup_screen(self):
        if not self.need("setup"):
            return
        d = self.json_body() or {}
        self.b.setup_screen = d.get("screen")
        self.send(200, {})

    def post_api_setup_finish(self):
        if not self.need("setup"):
            return
        b = self.b
        if b.admin == "unset":
            return self.err(409, "no_password")
        b.finish("by the page")
        self.send(200, {})

    # ---- admin -----------------------------------------------------------------

    def new_session(self, stay=False):
        sid = base64.urlsafe_b64encode(os.urandom(18)).decode()
        b = self.b
        old = self.cookie()
        if old in b.stay:
            b.stay.remove(old)
        if stay:
            b.stay = b.stay[-7:] + [sid]
            return self.stay_cookie(sid)
        b.sessions[sid] = now()
        while len(b.sessions) > 4:
            del b.sessions[min(b.sessions, key=b.sessions.get)]
        return {"Set-Cookie": "kb_session=%s; HttpOnly; SameSite=Strict; Path=/; Max-Age=604800" % sid}

    @staticmethod
    def stay_cookie(sid):
        return {"Set-Cookie": "kb_session=%s; HttpOnly; SameSite=Strict; Path=/; Max-Age=34560000" % sid}

    def post_api_admin_password(self):
        b = self.b
        d = self.json_body() or {}
        if b.admin == "set":
            return self.err(409, "password_set")
        if b.mode == "setup" and self.via() == "hotspot":
            return self.err(403, "home_network_only")
        if len(d.get("password") or "") < 8:
            return self.err(400, "bad_request")
        b.admin = "set"
        b.admin_password = d["password"]
        b.log("I", "http", "admin password set")
        self.send(200, {}, headers=self.new_session())

    def post_api_admin_decline(self):
        b = self.b
        if b.admin == "set":
            return self.err(409, "password_set")
        if self.via() != "home":
            return self.err(403, "home_network_only")
        b.admin = "declined"
        b.log("W", "http", "admin password declined: the home network is trusted")
        self.send(200, {})

    def delete_api_admin_password(self):
        """Remove the password from Name & Network: the bridge then goes
        without one, as if it had been declined."""
        if not self.need("admin"):
            return
        b = self.b
        if b.admin != "set":
            return self.err(409, "no_password")
        if self.via() != "home":
            return self.err(403, "home_network_only")
        if not self.check_password(self.json_body() or {}):
            return
        b.admin = "declined"
        b.admin_password = None
        b.sessions.clear()
        b.stay.clear()
        b.log("W", "http", "admin password removed")
        self.send(200, {})

    def check_password(self, d):
        """The admin password again, counted toward the sign-in limit."""
        b = self.b
        if b.failed_logins >= 5:
            self.err(429, "too_many_attempts", retry_s=30)
            return False
        if d.get("password") != b.admin_password:
            b.failed_logins += 1
            if b.failed_logins >= 5:
                later(30, lambda: setattr(b, "failed_logins", 0))
            b.log("W", "http", "wrong admin password")
            self.err(403, "wrong_password")
            return False
        b.failed_logins = 0
        return True

    def post_api_login(self):
        d = self.json_body() or {}
        if self.check_password(d):
            stay = d.get("stay") is True
            self.send(200, {"stay": stay}, headers=self.new_session(stay))

    def post_api_logout(self):
        if (self.json_body() or {}).get("all") is True:
            if not self.need("admin"):
                return
            self.b.sessions.clear()
            self.b.stay.clear()
            self.b.log("W", "http", "every device signed out")
        sid = self.cookie()
        if sid:
            self.b.sessions.pop(sid, None)
            if sid in self.b.stay:
                self.b.stay.remove(sid)
        self.send(200, {}, headers={"Set-Cookie": "kb_session=; Max-Age=0; Path=/"})

    # ---- network and time zone ---------------------------------------------------

    def network_view(self):
        b = self.b
        return {"hostname": b.hostname, "default_hostname": HOSTNAME, "ipv4": dict(b.ipv4), "current": b.current()}

    def get_api_network(self):
        if self.need("admin"):
            self.send(200, self.network_view())

    def put_api_network(self):
        if not self.need("admin"):
            return
        b = self.b
        d = self.json_body()
        if not isinstance(d, dict) or not ({"hostname", "ipv4"} & set(d)):
            return self.err(400, "bad_request")
        host = d.get("hostname", b.hostname)
        if host is None:
            host = HOSTNAME
        if not isinstance(host, str) or not HOST_RE.match(host):
            return self.err(400, "bad_hostname")
        v = d.get("ipv4", b.ipv4)
        if not isinstance(v, dict) or v.get("mode") not in ("dhcp", "static"):
            return self.err(400, "bad_request")
        if v["mode"] == "static" and bad_ipv4(v):
            return self.err(400, "bad_address")
        if host != b.hostname:
            b.hostname = host
            b.wifi["hostname"] = b.hostname + ".local"
            b.log("I", "wifi", "hostname %s.local" % b.hostname)
        if "ipv4" in d:
            b.ipv4 = {k: (v.get(k) or "") if v["mode"] == "static" else "" for k in ("ip", "netmask", "gateway", "dns")}
            b.ipv4["mode"] = v["mode"]
            b.log("I", "wifi", "IPv4 %s" % (b.ipv4["ip"] if v["mode"] == "static" else "from DHCP"))
        self.send(200, self.network_view())

    def get_api_timezone(self):
        if self.need("admin"):
            self.send(200, self.b.tz)

    def put_api_timezone(self):
        if not self.need("admin"):
            return
        d = self.json_body()
        tz = self.b.tz
        if not isinstance(d, dict) or not isinstance(d.get("auto"), bool):
            return self.err(400, "bad_request")
        if d["auto"]:
            tz["auto"] = True
        elif not valid_rule(d.get("rule")) or not isinstance(d.get("name"), str):
            return self.err(400, "bad_request")
        else:
            tz.update(auto=False, name=d["name"][:63], rule=d["rule"], offset_min=rule_offset(d["rule"]))
        self.b.log("I", "boot", "time zone %s" % ("automatic" if tz["auto"] else tz["rule"]))
        self.send(200, tz)

    # ---- status and units -----------------------------------------------------------

    def get_api_status(self):
        if self.need("admin"):
            b = self.b
            self.send(200, {"bridge": b.bridge_summary(), "units": [b.summary(u) for u in b.units]})

    def get_api_bridge(self):
        if not self.need("admin"):
            return
        b = self.b
        s = b.bridge_summary()
        on = b.mqtt["enabled"] and bool(b.mqtt["host"])
        ints = [{k: g[k] for k in ("id", "brand", "units", "account")} for g in b.info("home", True)["integrations"]]
        self.send(200, {
            "firmware": {"version": b.version, "slot": b.slot, "built": "2026-12-15 10:00:00", "idf": "v6.0-mock",
                         "matter": "mock" if b.sc["platforms"] == "both" else None, "homekit": "mock",
                         "image_size": 1500000, "slot_size": 3932160},
            "running": {"uptime_s": s["uptime_s"], "started_at": int(b.started), "restart_reason": b.restart_reason,
                        "boot_count": b.boot_count, "clock_synced": True,
                        "brownouts": 3 if b.sc["power"] == "brownouts" else 0,
                        "brownout_at": int(b.started) - 600 if b.sc["power"] == "brownouts" else None},
            "hardware": {"chip": "ESP32", "revision": "3.1", "cores": 2, "mhz": 240,
                         "flash": 4194304 if b.sc["edition"] == "flash" else 8388608,
                         "psram": 0 if b.reduced() else 4194304, "mac": "02:00:00:00:0a:1b", "bridge_id": BRIDGE_ID},
            "memory": {"heap_free": s["heap_free"], "heap_min": s["heap_min"], "heap_total": s["heap_total"],
                       "heap_largest": 110592, "psram_free": None if b.reduced() else 3900000},
            "network": dict(b.current(), ssid=b.net_ssid, rssi=s["rssi"], rssi_level="good", channel=6,
                            bssid="02:00:00:00:00:01", hostname=b.hostname + ".local", hotspot=b.mode == "setup"),
            "services": {"platform": b.platform, "controllers": s["controllers"],
                         "mqtt": {"state": s["mqtt"], "broker": "%s:%d" % (b.mqtt["host"], b.mqtt["port"]) if on else None,
                                  "tls": on and b.mqtt["tls"], "client_id": b.mqtt_topic() if on else None},
                         "integrations": ints},
        })

    def get_api_bridge_debug(self):
        if not self.need("admin"):
            return
        b = self.b
        s = b.bridge_summary()
        text = "\n".join([
            "KazeBridge32 %s (slot %s), mock" % (b.version, b.slot),
            "bridge ID %s, ESP32 rev 3.1, 2 cores, 240 MHz, flash 8 MB, PSRAM none" % BRIDGE_ID,
            "uptime %d s, restart reason %s, boot count %d" % (s["uptime_s"], b.restart_reason, b.boot_count),
            "heap free %d, lowest %d, largest 110592" % (s["heap_free"], s["heap_min"]),
            "Wi-Fi RSSI %d dBm, channel 6" % s["rssi"],
            "platform %s, %d controllers; MQTT %s" % (b.platform, s["controllers"], s["mqtt"]),
            "units: %d" % len(b.units),
        ]) + "\n"
        self.send(200, text, "text/plain")

    def get_api_units(self, uid):
        if not self.need("admin"):
            return
        u = self.b.unit(uid)
        if not u:
            return self.err(404, "not_found")
        self.send(200, self.b.detail(u))

    def get_api_units_debug(self, uid):
        if not self.need("admin"):
            return
        u = self.b.unit(uid)
        if not u:
            return self.err(404, "not_found")
        d = self.b.detail(u)
        lines = ["%s: %s" % (k, json.dumps(d[k], ensure_ascii=False)) for k in
                 ("id", "protocol", "health", "updated_s", "errors_today", "last_error", "resp_ms", "firmware", "state")]
        self.send(200, "KazeBridge32 %s unit debug (mock)\n%s\n" % (self.b.version, "\n".join(lines)), "text/plain")

    def patch_api_units(self, uid):
        if not self.need("admin"):
            return
        u = self.b.unit(uid)
        d = self.json_body() or {}
        if not u:
            return self.err(404, "not_found")
        show = d.get("show")
        has = self.b.detail(u)["show"]
        if "name" in d and not (d.get("name") or "").strip():
            return self.err(400, "bad_request")
        cool = d.get("cool_only")
        if "name" not in d and not isinstance(show, dict) and not isinstance(cool, bool):
            return self.err(400, "bad_request")
        if "cool_only" in d and not isinstance(cool, bool):
            return self.err(400, "bad_request")
        if isinstance(cool, bool) and "cool_only" not in self.b.detail(u):
            return self.err(409, "unsupported")
        if show is not None and (not isinstance(show, dict) or
                                 any(k not in has or not isinstance(v, bool) for k, v in show.items())):
            return self.err(400, "bad_request")
        if "name" in d:
            u["name"] = d["name"].strip().encode("utf-8")[:63].decode("utf-8", "ignore")
        if show:
            u.setdefault("show", {}).update(show)
            self.b.log("I", "hap", "%s: accessory updated" % u["name"])
        if isinstance(cool, bool):
            u["cool_only"] = cool
        self.b.emit({"type": "units"})
        self.send(200, {})

    def delete_api_units(self, uid):
        if not self.need("admin"):
            return
        b = self.b
        u = b.unit(uid)
        if not u:
            return self.err(404, "not_found")
        b.units.remove(u)
        b.log("I", "poll", "removed %s" % u["name"])
        b.emit({"type": "units"})
        self.send(200, {})

    def post_api_units_poll(self, uid):
        if not self.need("admin"):
            return
        b = self.b
        u = b.unit(uid)
        if not u:
            return self.err(404, "not_found")

        def done():
            if u.get("health") == "offline":
                b.log("E", "poll", "%-8s connect failed: EHOSTUNREACH" % u["name"][:8])
                u["errors_today"] += 1
            else:
                u["last_ok"] = now()
                b.log("I", "poll", "%-8s %s ok %d ms" % (u["name"][:8], u["protocol"] or "-", u.get("resp_ms") or 0))
            b.emit({"type": "unit", "unit": b.summary(u)})
        later(0.9, done)
        self.send(202, {})

    def post_api_units_command(self, uid):
        if not self.need("admin"):
            return
        b = self.b
        u = b.unit(uid)
        if not u:
            return self.err(404, "not_found")
        d = self.json_body()
        keys = ("power", "mode", "mode_name", "setpoint", "fan", "swing_v", "swing_h", "target_humidity", "features")
        if not isinstance(d, dict) or not d or any(k not in keys for k in d):
            return self.err(400, "bad_request")
        # The bridge's checks: types and names it knows are a bad request,
        # a value this unit doesn't offer is unsupported.
        types = {"power": bool, "swing_v": bool, "swing_h": bool, "mode": str, "mode_name": str, "fan": str,
                 "features": dict}
        if (any(k in d and not isinstance(d[k], t) for k, t in types.items())
                or any(k in d and (isinstance(d[k], bool) or not isinstance(d[k], (int, float)))
                       for k in ("setpoint", "target_humidity"))
                or d.get("mode", "auto") not in ("auto", "cool", "heat", "dry", "fan")
                or d.get("fan", "auto") not in ["auto", "quiet"] + [str(n) for n in range(1, 11)]):
            return self.err(400, "bad_request")
        caps = b.detail(u)["caps"]
        climate = u.get("kind") == "climate"
        if (("mode" in d and (not climate or d["mode"] not in caps["modes"]))
                or ("mode_name" in d and d["mode_name"] not in caps["mode_names"])
                or ("setpoint" in d and not climate) or ("fan" in d and d["fan"] not in caps["fan"])):
            return self.err(409, "unsupported")
        if u.get("health") == "offline" or not u.get("state"):
            return self.err(409, "offline")
        if "setpoint" in d:
            step = caps["setpoint_step"] or 0.5
            d["setpoint"] = min(caps["setpoint_max"], max(caps["setpoint_min"], round(d["setpoint"] / step) * step))

        # The unit's task writes it a moment later, as on the bridge; with
        # command=ignored the unit answers but nothing changes.
        def done():
            st = u["state"]
            main = b.by_main(u)
            if u.get("zone_of") and d.get("mode", st["mode"]) != st["mode"]:
                # Another zone's to choose: the rest goes through, without the target meant for it.
                d.pop("mode")
                d.pop("setpoint", None)
            if b.sc["command"] == "ok":
                st.update({k: v for k, v in d.items() if k in st and k != "features"})
                st["features"] = dict(st.get("features") or {}, **d.get("features", {}))
                st["activity"] = "off" if not st["power"] else ACTIVITY.get(st["mode"], st["activity"]) if climate else st["activity"]
                u["last_ok"] = now()
            what = " ".join("%s %s" % (k, json.dumps(v)) for k, v in d.items())
            b.log("I", "poll", "%-8s %s" % (u["name"][:8], what))
            b.emit({"type": "unit", "unit": b.summary(u)})
        later(0.8, done)
        self.send(202, {})

    def post_api_restart(self):
        if not self.need("admin"):
            return
        self.b.log("I", "boot", "restart requested from the settings page")
        self.b.restart("restart")
        self.send(202, {})

    # ---- logs and MQTT ------------------------------------------------------------

    def get_api_logs(self):
        if self.need("admin"):
            after = int(self._query.get("after", ["0"])[0])
            if after > self.b.seq:
                after = 0
            self.send(200, {"lines": [l for l in self.b.logs if l["seq"] > after], "seq": self.b.seq})

    def mqtt_view(self):
        m = self.b.mqtt
        return {"enabled": m["enabled"], "host": m["host"], "port": m["port"], "tls": m["tls"], "user": m["user"],
                "password": {"set": m["password_set"]}, "topic": self.b.mqtt_topic(),
                "topic_default": "kaze_" + BRIDGE_ID, "telemetry_s": m["telemetry_s"],
                "ha_discovery": m["ha_discovery"], "state": m["state"] if m["enabled"] else "off", "error": m["error"]}

    def get_api_mqtt(self):
        if self.need("admin"):
            self.send(200, self.mqtt_view())

    def put_api_mqtt(self):
        if not self.need("admin"):
            return
        b = self.b
        d = self.json_body()
        if d is None:
            return self.err(400, "bad_request")
        # The bridge's checks, in its order.
        host = d.get("host", b.mqtt["host"])
        if not isinstance(host, str) or len(host.encode()) >= 64 or "/" in host:
            return self.err(400, "bad_host")
        port = d.get("port", b.mqtt["port"])
        if not isinstance(port, int) or not 1 <= port <= 65535:
            return self.err(400, "bad_port")
        for k in ("user", "password"):
            if d.get(k) is not None and (not isinstance(d[k], str) or len(d[k].encode()) >= 64):
                return self.err(400, "bad_request")
        # Null, empty or the default: follow the default.
        topic = d.get("topic", b.mqtt["topic"])
        if topic in ("", "kaze_" + BRIDGE_ID):
            topic = None
        if topic is not None and (not isinstance(topic, str) or not 1 <= len(topic) <= 32
                                  or any(not (ch.isascii() and (ch.isalnum() or ch in "-_")) for ch in topic)):
            return self.err(400, "bad_topic")
        tele = d.get("telemetry_s", b.mqtt["telemetry_s"])
        if not isinstance(tele, int) or not 10 <= tele <= 3600:
            return self.err(400, "bad_request")
        if d.get("enabled", b.mqtt["enabled"]) and not host:
            return self.err(400, "bad_host")
        if d.get("tls") is True and b.reduced():
            return self.err(409, "needs_full")
        if d.get("enabled", b.mqtt["enabled"]) and d.get("tls", b.mqtt["tls"]) and not b.tls_keep_fits("mqtt"):
            return self.err(409, "connection_limit")
        m = b.mqtt
        for k in ("enabled", "host", "port", "tls", "user", "telemetry_s", "ha_discovery"):
            if k in d:
                m[k] = d[k]
        if "topic" in d:
            m["topic"] = topic
        if "password" in d:
            m["password_set"] = d["password"] is not None
        for u in b.units:
            if "mqtt_topic" in u:
                u["mqtt_topic"] = b.mqtt_topic() + u["mqtt_topic"][u["mqtt_topic"].rfind("/"):]
        if not m["enabled"]:
            m.update(state="off", error=None)
            b.emit({"type": "mqtt", "state": "off", "error": None})
            return self.send(202, {})
        m.update(state="connecting", error=None)
        b.emit({"type": "mqtt", "state": "connecting", "error": None})

        def done():
            if b.sc["mqtt"] == "error" or m["host"] == "fail":
                m.update(state="error", error="refused")
                b.log("E", "mqtt", "connect to %s:%s failed: connection refused" % (m["host"], m["port"]))
            else:
                m.update(state="connected", error=None)
                b.log("I", "mqtt", "connected to %s:%s" % (m["host"], m["port"]))
            b.emit({"type": "mqtt", "state": m["state"], "error": m["error"]})
        later(1.6, done)
        self.send(202, {})

    # ---- usage statistics ------------------------------------------------------------

    def need_usage(self):
        if not self.need("admin"):
            return False
        if self.via() != "home":
            self.err(403, "home_network_only")
            return False
        u = self.b.usage_info()
        if not u or "ready" in u:
            self.err(404, "not_found")
            return False
        return True

    def get_api_usage(self):
        if self.need_usage():
            self.send(200, self.b.usage_view())

    def put_api_usage(self):
        b = self.b
        if not self.need_usage():
            return
        d = self.json_body() or {}
        share = d.get("share")
        if not (isinstance(share, bool) if "share" in d else d.get("seen") is True):
            return self.err(400, "bad_request")
        if b.sc["usage_save"] == "fail" and "share" in d:
            return self.err(500, "storage")
        b.usage["seen"] = True
        if "share" in d and share is not b.usage["share"]:
            b.usage["share"] = share
            if not (share and b.usage.pop("again", False) and b.usage_id):  # a second yes goes on with the number
                b.usage_id = "%d.%d" % (random.randint(1, 2**31 - 1), random.randint(1, 2**31 - 1)) if share else None
                b.usage_sent = None
            b.usage.pop("again", None)
            b.log("I", "cloud", "Usage statistics turned %s" % ("on" if share else "off"))
        self.send(200, b.usage_view())

    # ---- firmware ------------------------------------------------------------------

    def firmware_view(self):
        b = self.b
        chs = self.channels()
        return {"version": b.version, "slot": b.slot, "previous": b.previous,
                "source": "kazebridge32.ctsite.cc/firmware", "channel": b.channel if b.channel in chs else "stable",
                "channels": chs, "chip": "ESP32", "build": "esp32",
                "signed_only": b.signed_only, "ota": b.ota}

    def channels(self):
        return ["stable", "beta"] if self.b.sc["channels"] == "both" else ["stable"]

    def put_api_firmware_channel(self):
        if not self.need("admin"):
            return
        d = self.json_body() or {}
        if d.get("channel") not in self.channels():
            return self.err(400, "bad_channel")
        if self.b.ota["phase"] in ("download", "upload", "verify", "restart", "confirm"):
            return self.err(409, "busy")
        # Kept even when a later scenario offers fewer channels, as the bridge does.
        self.b.channel, self.b.looked = d["channel"], False
        self.ota_event()
        self.send(200, self.firmware_view())

    def put_api_firmware(self):
        if not self.need("admin"):
            return
        on = (self.json_body() or {}).get("signed_only")
        if not isinstance(on, bool):
            return self.err(400, "bad_request")
        if self.b.ota["phase"] in ("download", "upload", "verify", "restart", "confirm"):
            return self.err(409, "busy")
        self.b.signed_only = on
        self.b.log("W", "ota", "Official Versions Only is %s" % ("on" if on else "off: firmware the project didn't sign can be installed"))
        if self.b.ota["phase"] == "rejected":
            self.b.ota.update(phase="idle", error=None)
        self.send(200, self.firmware_view())

    def get_api_firmware(self):
        if self.need("admin"):
            self.send(200, self.firmware_view())

    def post_api_firmware_check(self):
        if not self.need("admin"):
            return
        time.sleep(0.9)
        u = self.b.sc["update"]
        if u == "check_failed":
            return self.err(502, "check_failed")
        latest, notes = self.b.release()
        self.b.looked = True
        self.ota_event()
        newer = version_key(latest) > version_key(self.b.version)
        back = self.b.own and not newer
        self.send(200, {"latest": latest, "available": newer or back, "newer": newer, "back": back, "notes": notes})

    def ota_event(self):
        o = self.b.ota
        self.b.emit(dict(o, type="ota", update=self.b.update()))

    def install(self, version, phase, start_pct=0, own=False):
        """Download (or upload) progress, signature check, restart, self-test."""
        b = self.b

        def run():
            if phase == "download":
                for pct in range(start_pct, 101, 10):
                    shown = None if b.sc["size"] == "unknown" else pct
                    b.ota.update(phase="download", pct=shown, version=version, error=None)
                    self.ota_event()
                    time.sleep(0.4)
            b.ota.update(phase="verify", pct=None)
            self.ota_event()
            time.sleep(1.0)
            b.ota.update(phase="restart")
            self.ota_event()
            b.log("I", "ota", "image %s verified, restarting" % version)

            def swap():
                b.previous, b.version, b.own, b.looked = b.version, version, own, False
                b.slot = "ota_1" if b.slot == "ota_0" else "ota_0"
                b.ota.update(phase="confirm")

                def confirmed():
                    b.ota.update(phase="done")
                    b.log("I", "ota", "running %s, marked valid" % version)
                    self.ota_event()
                later(3, confirmed)
            b.restart("update", swap)
        threading.Thread(target=run, daemon=True).start()

    def post_api_firmware_install(self):
        if not self.need("admin"):
            return
        if self.b.ota["phase"] in ("download", "upload", "verify", "restart", "confirm"):
            return self.err(409, "busy")
        # The page names the version whose notes it showed.
        latest = RELEASES[self.firmware_view()["channel"]][0]
        v = (self.json_body() or {}).get("version")
        if v is not None and v != latest:
            return self.err(409, "changed")
        if version_key(latest) <= version_key(self.b.version) and not self.b.own:
            return self.err(502, "check_failed")
        self.b.log("I", "ota", "downloading %s" % latest)
        self.install(latest, "download")
        self.send(202, {})

    def post_api_firmware_upload(self):
        if not self.need("admin"):
            return
        b = self.b
        data = self.body()
        outcome = b.sc["upload"]
        own = outcome == "auto" and (b"UNSIGNED" in data or b"BADSIG" in data)
        if outcome == "auto":
            if not data or data[0] != 0xE9:
                outcome = "not_firmware"
            elif b"DAMAGED" in data:
                outcome = "damaged"
            elif b"UNSIGNED" in data and b.signed_only:
                outcome = "unsigned"
            elif b"BADSIG" in data and b.signed_only:
                outcome = "bad_signature"
            elif b"CHIP-S3" in data:
                outcome = "wrong_chip"
            elif b"FLASH-4MB" in data:
                outcome = "wrong_build"
            else:
                outcome = "ok"
        time.sleep(1.0)
        if outcome != "ok":
            b.log("W", "ota", "rejected upload (%d bytes): %s, boot slot unchanged" % (len(data), outcome))
            if outcome == "wrong_chip":
                return self.err(400, "wrong_chip", image_chip="ESP32-S3", chip="ESP32")
            if outcome == "wrong_build":
                return self.err(400, "wrong_build", image_flash="4MB", flash="8MB")
            return self.err(400, outcome)
        b.log("I", "ota", "upload of %d bytes verified" % len(data))
        b.ota.update(phase="restart", version="0.1.1-upload", pct=None, error=None)

        def swap():
            b.previous, b.version, b.own = b.version, "0.1.1-upload", own
            b.slot = "ota_1" if b.slot == "ota_0" else "ota_0"
            b.ota.update(phase="confirm")

            def confirmed():
                b.ota.update(phase="done")
                self.ota_event()
            later(3, confirmed)
        b.restart("update", swap)
        self.send(200, {})

    # ---- settings backup -------------------------------------------------------------

    def post_api_backup(self):
        if not self.need("admin"):
            return
        b = self.b
        d = self.json_body() or {}
        # A bridge without a password sends it at once.
        if b.admin == "set" and not self.check_password(d):
            return
        doc = {"kazebridge32_backup": 1, "bridge_id": BRIDGE_ID, "firmware": b.version, "created_at": int(now()),
               "docs": {"net": {"ssid": b.wifi["ssid"] or "Home Network", "pass": "mock-password"},
                        "mqtt": {"host": b.mqtt["host"], "port": b.mqtt["port"]}}}
        for i, u in enumerate(b.units):
            doc["docs"]["u%02d" % i] = {"id": u["id"], "name": u["name"]}
        name = "kazebridge32-%s-%s.json" % (BRIDGE_ID.lower(), time.strftime("%Y-%m-%d"))
        self.send(200, json.dumps(doc, ensure_ascii=False, indent=1), "application/json",
                  {"Content-Disposition": 'attachment; filename="%s"' % name})

    def parse_backup(self):
        try:
            d = json.loads(self.body() or b"null")
        except ValueError:
            return None
        if not isinstance(d, dict) or d.get("kazebridge32_backup") != 1 or not isinstance(d.get("docs"), dict):
            return None
        return d

    def post_api_restore_check(self):
        if not self.need("admin"):
            return
        d = self.parse_backup()
        if not d:
            return self.err(400, "not_a_backup")
        docs = d["docs"]
        units = sum(1 for k in docs if k.startswith("u") and k[1:].isdigit())
        fw = str(d.get("firmware") or "")
        self.send(200, {"bridge_id": d.get("bridge_id"), "firmware": fw, "created_at": d.get("created_at"),
                        "network": (docs.get("net") or {}).get("ssid"), "units": units,
                        "same_bridge": d.get("bridge_id") == BRIDGE_ID,
                        "newer": fw > self.b.version})

    def post_api_restore(self):
        if not self.need("admin"):
            return
        if not self.parse_backup():
            return self.err(400, "not_a_backup")
        self.b.log("I", "boot", "settings restored, restarting")
        self.b.restart("restore", self.b.stay.clear)
        self.send(202, {})

    def post_api_factory_reset(self):
        if not self.need("admin"):
            return
        b = self.b
        d = self.json_body() or {}
        if str(d.get("bridge_id") or "").upper() != BRIDGE_ID:
            return self.err(400, "bad_confirm")
        if b.admin == "set" and not self.check_password(d):
            return
        b.log("W", "boot", "erasing every setting, restarting")

        def erased():
            # As right after installing: setup mode, nothing saved.
            b.sc.update(mode="setup", admin="unset", accounts="none")
            b.reset()
        b.restart("power_on", erased)
        self.send(202, {})


class Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, addr, bridge, verbose):
        super().__init__(addr, Handler)
        self.bridge = bridge
        self.verbose = verbose
        self.built_at = 0
        self.build_lock = threading.Lock()

    def sources_mtime(self):
        files = (list((ROOT / "web" / "src").glob("*")) + list(I18N_SRC.rglob("*.json"))
                 + [ROOT / "tools" / "i18n.py", ROOT / "tools" / "build_web.py"])
        return max((f.stat().st_mtime for f in files), default=0)

    def rebuild_if_changed(self):
        with self.build_lock:
            m = self.sources_mtime()
            if m <= self.built_at and (DIST / "index.html.gz").exists():
                return
            build()
            self.built_at = m


def build():
    r = subprocess.run([sys.executable, "-B", str(ROOT / "tools" / "build_web.py"), "--i18n", str(I18N_SRC),
                        "--warn-size"])
    if r.returncode:
        print("mock: build_web.py failed; serving the last good build", file=sys.stderr)


def fmt_scenario(sc):
    return ",".join("%s=%s" % (k, v) for k, v in sc.items() if v != DEFAULTS[k]) or "(defaults)"


def parse_scenario(text):
    sc = dict(DEFAULTS)
    for item in filter(None, (text or "").split(",")):
        k, _, v = item.partition("=")
        k, v = k.strip(), v.strip()
        if k not in SCENARIOS or v not in SCENARIOS[k][0]:
            raise SystemExit("unknown scenario %r; choices:\n%s" % (item, scenario_help()))
        sc[k] = v
    return sc


def scenario_help():
    return "\n".join("  %-13s %-60s %s" % (k, "|".join(v[0]), v[1]) for k, v in SCENARIOS.items())


def main():
    ap = argparse.ArgumentParser(description="Fake KazeBridge32 for web UI work.",
                                 formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog="scenarios (first value is the default):\n" + scenario_help())
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--bind", default="127.0.0.1", help="address to listen on (default 127.0.0.1)")
    ap.add_argument("--scenario", default="", help="comma-separated key=value pairs, see below")
    ap.add_argument("-v", "--verbose", action="store_true", help="log every request")
    ap.add_argument("--i18n", default=str(i18n.I18N_DIR),
                    help="language data to build the page from (default: i18n); for example a copy "
                         "made by 'tools/i18n.py pseudo', to spot text that bypasses the string tables")
    args = ap.parse_args()
    global I18N_SRC
    I18N_SRC = Path(args.i18n).resolve()

    sc = parse_scenario(args.scenario)
    bridge = Bridge(sc, args.port)
    server = Server((args.bind, args.port), bridge, args.verbose)
    server.rebuild_if_changed()
    threading.Thread(target=bridge.ticker, daemon=True).start()
    sys.stdout.reconfigure(line_buffering=True)
    print("mock: serving on http://localhost:%d (as the setup hotspot) and http://127.0.0.1:%d (as the home network)"
          % (args.port, args.port))
    print("mock: scenario %s; admin password when set: %s" % (fmt_scenario(sc), ADMIN_PASSWORD))
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
