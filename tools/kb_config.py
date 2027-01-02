#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read the build options of config/user_config.h, Tasmota style.

    python3 tools/kb_config.py show
    python3 tools/kb_config.py get NAME
    python3 tools/kb_config.py signing CHIP
    python3 tools/kb_config.py generate --out DIR [--sdkconfig PATH] [--target CHIP]
    python3 tools/kb_config.py selftest

config/user_config.h holds every option with its default. A custom build
changes them in config/user_config_override.h (not tracked by git), with
#undef and #define, as Tasmota's user_config_override.h does. Both files
are read here, never compiled: the firmware build runs `generate` before
the ESP-IDF project starts, which writes into DIR

  kb_config.sdkconfig  the options backed by Kconfig, as sdkconfig lines;
                       the build lists it last in SDKCONFIG_DEFAULTS
  kb_config.cmake      the options the build itself needs (Matter, the
                       UI languages)
  kb_config_gen.h      every option as a C macro KB_CFG_<NAME>, with the
                       certificate files read into C strings

and, when PATH (the build's sdkconfig) already exists, rewrites the lines
of the Kconfig-backed options in it, so a changed header always wins over
an sdkconfig kept from an earlier build. An option set to its "automatic"
value (0, -1 or "") is removed from that file instead, so the chip's
default applies again.

Whether the images are signed is settled here too, at every configure: with
a private key (KB_SIGNING_KEY, else the chip's file in keys/) they are,
without one they are not. A key is never made up. `signing` says which.

Standard library only, like the other build tools.
"""

import argparse
import json
import os
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CONFIG_DIR = ROOT / "config"
DEFAULTS = CONFIG_DIR / "user_config.h"
OVERRIDE = CONFIG_DIR / "user_config_override.h"
LANGUAGES = ROOT / "i18n" / "languages.json"


class ConfigError(Exception):
    pass


# ---------------------------------------------------------------- options
#
# name: (type, Kconfig symbol or None, automatic value or None)
#
# Types: "bool" (0 or 1), "int", "str". A Kconfig-backed option with an
# automatic value leaves that symbol to the chip's defaults while it holds
# that value. Every option must have a default in user_config.h.

OPTIONS = {
    # Brands
    "KB_INT_DAIKIN": ("bool", "CONFIG_KB_INT_DAIKIN", None),
    "KB_INT_ONECTA": ("bool", "CONFIG_KB_INT_ONECTA", None),
    "KB_INT_SKYPORTHOME": ("bool", "CONFIG_KB_INT_SKYPORTHOME", None),
    "KB_INT_PANASONIC": ("bool", "CONFIG_KB_INT_PANASONIC", None),
    "KB_INT_COMFORTCLOUD": ("bool", "CONFIG_KB_INT_COMFORTCLOUD", None),
    "KB_INT_HITACHI": ("bool", "CONFIG_KB_INT_HITACHI", None),
    "KB_INT_AIRCLOUD": ("bool", "CONFIG_KB_INT_AIRCLOUD", None),
    "KB_INT_EXOSITE": ("bool", "CONFIG_KB_INT_EXOSITE", None),
    "KB_INT_MHI": ("bool", "CONFIG_KB_INT_MHI", None),
    "KB_INT_ECHONET": ("bool", "CONFIG_KB_INT_ECHONET", None),
    "KB_INT_AIRZONE": ("bool", "CONFIG_KB_INT_AIRZONE", None),
    "KB_INT_AIRMON": ("bool", "CONFIG_KB_INT_AIRMON", None),
    "KB_INT_DYSON": ("bool", "CONFIG_KB_INT_DYSON", None),
    "KB_INT_MIHOME": ("bool", "CONFIG_KB_INT_MIHOME", None),
    "KB_INT_MELECTW": ("bool", "CONFIG_KB_INT_MELECTW", None),
    "KB_INT_MELEC": ("bool", "CONFIG_KB_INT_MELEC", None),
    "KB_INT_KUMO": ("bool", "CONFIG_KB_INT_KUMO", None),
    # Smart home platforms
    "KB_MATTER": ("bool", None, None),
    # Web UI languages
    "KB_UI_LANGUAGES": ("str", None, None),
    "KB_UI_DEFAULT_LANGUAGE": ("str", None, None),
    # Firmware updates
    "KB_OTA_URL": ("str", None, None),
    "KB_OTA_BETA_URL": ("str", None, None),
    "KB_ONECTA_APP_URL": ("str", None, None),
    "KB_OTA_CA_FILE": ("str", None, None),
    "KB_OTA_BUILD": ("str", "CONFIG_KB_OTA_BUILD", ""),
    "KB_FIRMWARE_NAME": ("str", "CONFIG_KB_FIRMWARE_NAME", ""),
    "KB_SIGNING_KEY": ("str", None, None),  # signing_lines()
    # Usage statistics
    "KB_USAGE_URL": ("str", None, None),
    # MQTT
    "KB_MQTT_CA_FILE": ("str", None, None),
    # First-boot presets
    "KB_WIFI_SSID": ("str", None, None),
    "KB_WIFI_PASSWORD": ("str", None, None),
    "KB_MQTT_HOST": ("str", None, None),
    "KB_MQTT_PORT": ("int", None, None),
    "KB_MQTT_TLS": ("bool", None, None),
    "KB_MQTT_USER": ("str", None, None),
    "KB_MQTT_PASSWORD": ("str", None, None),
    "KB_MQTT_PREFIX": ("str", None, None),
    # Setup hotspot
    "KB_HOTSPOT_PASSWORD": ("str", None, None),
    # Hardware and limits
    "KB_MAX_UNITS": ("int", "CONFIG_KB_MAX_UNITS", 0),
    "KB_TLS_SLOTS": ("int", "CONFIG_KB_TLS_SLOTS", 0),
    "KB_BUTTON_GPIO": ("int", "CONFIG_KB_BUTTON_GPIO", -1),
}

# Options whose value names a file: relative paths are taken from config/.
FILE_OPTIONS = ("KB_OTA_CA_FILE", "KB_MQTT_CA_FILE", "KB_SIGNING_KEY")


# ---------------------------------------------------------------- parsing

TOKEN = re.compile(r'\s*(?:"((?:[^"\\\n]|\\.)*)"|(-?(?:0[xX][0-9a-fA-F]+|\d+))\b|(true|false)\b)')
ESCAPES = {"n": "\n", "t": "\t", "r": "\r", "\\": "\\", '"': '"', "'": "'", "0": "\0"}


def strip_comments(text):
    """Remove // and /* */ comments outside string literals."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c == '"':
            j = i + 1
            while j < n and text[j] != '"' and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            out.append(text[i:j + 1])
            i = j + 1
        elif text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            # Keep the line count, for error messages.
            out.append("\n" * text.count("\n", i, n if j < 0 else j))
            i = n if j < 0 else j + 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


def unescape(s):
    return re.sub(r"\\(.)", lambda m: ESCAPES.get(m.group(1), m.group(1)), s)


def parse_value(raw, where):
    """A #define value: an integer, true/false, or adjacent string literals."""
    pos, strings, other = 0, [], None
    raw = raw.strip()
    if not raw:
        raise ConfigError("%s: #define without a value" % where)
    while pos < len(raw):
        m = TOKEN.match(raw, pos)
        if not m:
            raise ConfigError("%s: can't read the value %r: use a number, 0 or 1, or a \"string\"" % (where, raw))
        if m.group(1) is not None:
            strings.append(unescape(m.group(1)))
        elif other is not None or strings:
            raise ConfigError("%s: can't read the value %r" % (where, raw))
        elif m.group(2) is not None:
            other = int(m.group(2), 0)
        else:
            other = 1 if m.group(3) == "true" else 0
        pos = m.end()
        if other is not None and raw[pos:].strip():
            raise ConfigError("%s: can't read the value %r" % (where, raw))
    return "".join(strings) if strings else other


def read_defines(path, values=None, defaults=False):
    """Apply the #define and #undef lines of one header to `values`.

    Other preprocessor lines (#pragma, #include, #if...) are ignored: the
    file is read, never compiled. The defaults file may not #undef; an
    override must #undef an option before defining it again, so that the
    same file would also compile cleanly.
    """
    values = {} if values is None else values
    name = path.name
    raw_lines = strip_comments(path.read_text(encoding="utf-8")).split("\n")
    # Join continued lines (ending in a backslash), keeping the first one's number.
    joined, i = [], 0
    while i < len(raw_lines):
        n, line = i + 1, raw_lines[i]
        while line.rstrip().endswith("\\") and i + 1 < len(raw_lines):
            i += 1
            line = line.rstrip()[:-1] + " " + raw_lines[i]
        joined.append((n, line))
        i += 1
    undone = set()
    for n, line in joined:
        line = line.strip()
        if not line.startswith("#"):
            if line:
                raise ConfigError("%s:%d: only #define and #undef lines are read here" % (name, n))
            continue
        m = re.match(r"#\s*(define|undef)\s+([A-Za-z_]\w*)\s*(.*)$", line)
        if not m:
            continue
        what, key, raw = m.groups()
        where = "%s:%d" % (name, n)
        if key not in OPTIONS:
            raise ConfigError("%s: unknown option %s (see config/user_config.h for the list)" % (where, key))
        if what == "undef":
            if defaults:
                raise ConfigError("%s: #undef belongs in user_config_override.h" % where)
            undone.add(key)
            continue
        if not defaults and key not in undone:
            raise ConfigError("%s: write #undef %s before defining it again" % (where, key))
        values[key] = parse_value(raw, where)
    return values


def check_types(values):
    for key, (kind, _sym, _auto) in OPTIONS.items():
        if key not in values:
            raise ConfigError("user_config.h: %s has no default" % key)
        v = values[key]
        if kind == "str" and not isinstance(v, str):
            raise ConfigError("%s must be a \"string\"" % key)
        if kind in ("int", "bool") and not isinstance(v, int):
            raise ConfigError("%s must be a number" % key)
        if kind == "bool" and v not in (0, 1):
            raise ConfigError("%s must be 0 or 1" % key)


def language_codes(langs_path=LANGUAGES):
    with open(langs_path, encoding="utf-8") as f:
        reg = json.load(f)
    return reg["default"], [lang["code"] for lang in reg["languages"]]


def split_list(s):
    return [x for x in re.split(r"[\s,]+", s) if x]


def check_values(v, langs_path=LANGUAGES):
    """Checks that need more than the type, with messages for people."""
    if not any(v[k] for k in OPTIONS if k.startswith("KB_INT_")):
        raise ConfigError("at least one brand (KB_INT_*) must stay on")
    default, known = language_codes(langs_path)
    picked = split_list(v["KB_UI_LANGUAGES"])
    for code in picked:
        if code not in known:
            raise ConfigError("KB_UI_LANGUAGES: %s is not in i18n/languages.json (%s)" % (code, ", ".join(known)))
    if len(set(picked)) != len(picked):
        raise ConfigError("KB_UI_LANGUAGES lists a language twice")
    langs = picked or known
    d = v["KB_UI_DEFAULT_LANGUAGE"]
    if d and d not in langs:
        raise ConfigError("KB_UI_DEFAULT_LANGUAGE: %s is not one of the built-in languages (%s)" % (d, ", ".join(langs)))
    url = v["KB_OTA_URL"]
    if not re.match(r"^https?://[^\s/]+(/\S*)?$", url) or len(url) > 200:
        raise ConfigError("KB_OTA_URL must be an http:// or https:// address of at most 200 characters")
    beta = v["KB_OTA_BETA_URL"]
    if beta and (not re.match(r"^https?://[^\s/]+(/\S*)?$", beta) or len(beta) > 200):
        raise ConfigError("KB_OTA_BETA_URL must be \"\" or an http:// or https:// address of at most 200 characters")
    usage = v["KB_USAGE_URL"]
    if usage and (not re.match(r"^https?://[^\s/]+(/\S*)?$", usage) or len(usage) > 200):
        raise ConfigError("KB_USAGE_URL must be \"\" or an http:// or https:// address of at most 200 characters")
    app = v["KB_ONECTA_APP_URL"]
    if app and (not re.match(r"^https?://[^\s/]+(/\S*)?$", app) or len(app) > 200):
        raise ConfigError("KB_ONECTA_APP_URL must be \"\" or an http:// or https:// address of at most 200 characters")
    if v["KB_OTA_CA_FILE"] and not url.startswith("https://"):
        raise ConfigError("KB_OTA_CA_FILE is for an https:// KB_OTA_URL")
    if v["KB_OTA_BUILD"] and not re.match(r"^[a-z0-9][a-z0-9-]{0,23}$", v["KB_OTA_BUILD"]):
        raise ConfigError("KB_OTA_BUILD: lowercase letters, digits and -, at most 24")
    if len(v["KB_FIRMWARE_NAME"]) > 40:
        raise ConfigError("KB_FIRMWARE_NAME: at most 40 characters")
    if len(v["KB_WIFI_SSID"].encode()) > 32:
        raise ConfigError("KB_WIFI_SSID: at most 32 bytes")
    pw = v["KB_WIFI_PASSWORD"]
    if pw and not (8 <= len(pw) <= 63 or re.match(r"^[0-9A-Fa-f]{64}$", pw)):
        raise ConfigError("KB_WIFI_PASSWORD: 8 to 63 characters, or 64 hex digits, or \"\" for an open network")
    if pw and not v["KB_WIFI_SSID"]:
        raise ConfigError("KB_WIFI_PASSWORD needs KB_WIFI_SSID")
    hp = v["KB_HOTSPOT_PASSWORD"]
    if hp and not 8 <= len(hp) <= 63:
        raise ConfigError("KB_HOTSPOT_PASSWORD: 8 to 63 characters, or \"\" for an open hotspot")
    if v["KB_MQTT_HOST"] and ("/" in v["KB_MQTT_HOST"] or len(v["KB_MQTT_HOST"].encode()) >= 64):
        raise ConfigError("KB_MQTT_HOST: a host name or address, under 64 bytes, without /")
    if not 0 <= v["KB_MQTT_PORT"] <= 65535:
        raise ConfigError("KB_MQTT_PORT: 1 to 65535, or 0 for the default")
    for k in ("KB_MQTT_USER", "KB_MQTT_PASSWORD"):
        if len(v[k].encode()) >= 64:
            raise ConfigError("%s: under 64 bytes" % k)
    if v["KB_MQTT_PREFIX"] and not re.match(r"^[A-Za-z0-9_-]{1,16}$", v["KB_MQTT_PREFIX"]):
        raise ConfigError("KB_MQTT_PREFIX: 1 to 16 letters, digits, - or _")
    if v["KB_MAX_UNITS"] and not 1 <= v["KB_MAX_UNITS"] <= 64:
        raise ConfigError("KB_MAX_UNITS: 1 to 64, or 0 for the chip's default")
    if v["KB_TLS_SLOTS"] and not 1 <= v["KB_TLS_SLOTS"] <= 8:
        raise ConfigError("KB_TLS_SLOTS: 1 to 8, or 0 for the default")
    if not -1 <= v["KB_BUTTON_GPIO"] <= 48:
        raise ConfigError("KB_BUTTON_GPIO: 0 to 48, or -1 for the board's boot button")


def load(defaults=DEFAULTS, override=OVERRIDE, langs_path=LANGUAGES):
    """The resolved options, as a dict, and the files they came from."""
    if not defaults.exists():
        raise ConfigError("%s is missing" % defaults)
    v = read_defines(defaults, defaults=True)
    files = [defaults]
    if override.exists():
        read_defines(override, v)
        files.append(override)
    check_types(v)
    check_values(v, langs_path)
    return v, files


def config_path(value):
    p = Path(value)
    return p if p.is_absolute() else CONFIG_DIR / p


# The image signing scheme per chip (config/sdkconfig.defaults.<chip>):
# ECDSA P-256 on the classic ESP32, RSA-3072 on the others.
ECDSA_TARGETS = ("esp32",)
KEY_FILES = {"ecdsa": "keys/signing_key_ecdsa.pem", "rsa": "keys/signing_key_rsa3072.pem"}
# The project's public key. ESP-IDF wants one for the classic ESP32 when it
# doesn't sign the image itself; every build carries it, see kb_ota_slot.c.
ECDSA_PUBLIC = CONFIG_DIR / "certs" / "signing_key_ecdsa_public.bin"
OID_EC = bytes.fromhex("2a8648ce3d0201")        # id-ecPublicKey
OID_RSA = bytes.fromhex("2a864886f70d010101")   # rsaEncryption


def key_scheme(path):
    """'ecdsa', 'rsa' or None for a PEM private key file."""
    import base64
    try:
        text = path.read_text(encoding="ascii")
    except (OSError, UnicodeDecodeError) as e:
        raise ConfigError("KB_SIGNING_KEY: can't read %s (%s)" % (path, e))
    m = re.search(r"-----BEGIN ([A-Z ]*)PRIVATE KEY-----(.*?)-----END", text, re.S)
    if not m:
        raise ConfigError("KB_SIGNING_KEY: %s holds no PEM private key" % path)
    kind = m.group(1).strip()
    if kind == "EC":
        return "ecdsa"
    if kind == "RSA":
        return "rsa"
    try:
        der = base64.b64decode("".join(m.group(2).split()))
    except ValueError:
        return None
    return "ecdsa" if OID_EC in der else "rsa" if OID_RSA in der else None


def scheme_of(target):
    return "ecdsa" if target in ECDSA_TARGETS else "rsa"


def check_key(v, target):
    if not v["KB_SIGNING_KEY"] or not target:
        return
    want = scheme_of(target)
    got = key_scheme(config_path(v["KB_SIGNING_KEY"]))
    if got != want:
        raise ConfigError("KB_SIGNING_KEY: %s signs with %s, but %s images need %s. Make one with: espsecure.py "
                          "generate_signing_key %s KEYFILE"
                          % (v["KB_SIGNING_KEY"], got or "an unknown scheme", target,
                             "ECDSA P-256" if want == "ecdsa" else "RSA-3072",
                             "--version 1" if want == "ecdsa" else "--version 2 --scheme rsa3072"))


def signing_key(v, target, root=ROOT):
    """The private key that signs the build's images, or None."""
    if v["KB_SIGNING_KEY"]:
        return config_path(v["KB_SIGNING_KEY"])
    p = root / KEY_FILES[scheme_of(target)]
    return p if p.exists() else None


def quoted(sym, val):
    return '%s="%s"' % (sym, str(val).replace("\\", "\\\\").replace('"', '\\"'))


def signing_lines(v, target, root=ROOT):
    """Sign with the key there is, or build unsigned images without one."""
    build, key_sym, pub_sym = ("CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES", "CONFIG_SECURE_BOOT_SIGNING_KEY",
                               "CONFIG_SECURE_BOOT_VERIFICATION_KEY")
    key = signing_key(v, target, root)
    if key:
        return {build: build + "=y", key_sym: quoted(key_sym, key), pub_sym: None}
    return {build: "# %s is not set" % build, key_sym: None,
            pub_sym: quoted(pub_sym, ECDSA_PUBLIC) if target in ECDSA_TARGETS else None}


def target_of(sdkconfig):
    """The chip of an existing sdkconfig, else ESP-IDF's own default."""
    if sdkconfig and Path(sdkconfig).exists():
        m = re.search(r'^CONFIG_IDF_TARGET="(\w+)"', Path(sdkconfig).read_text(encoding="utf-8"), re.M)
        if m:
            return m.group(1)
    return "esp32"


def read_pem(key, value):
    if not value:
        return None
    p = config_path(value)
    try:
        pem = p.read_text(encoding="ascii")
    except (OSError, UnicodeDecodeError) as e:
        raise ConfigError("%s: can't read %s (%s)" % (key, p, e))
    if "-----BEGIN CERTIFICATE-----" not in pem:
        raise ConfigError("%s: %s holds no PEM certificate" % (key, p))
    return pem.strip() + "\n"


# ---------------------------------------------------------------- output

def c_string(s):
    if s is None:
        return "NULL"
    out = []
    for line in s.splitlines(True):
        esc = line.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n")
        out.append('"%s"' % esc)
    return " \\\n    ".join(out) if out else '""'


def kconfig_lines(v):
    """{symbol: sdkconfig line, or None to leave the symbol to its defaults}."""
    # esp_https_ota refuses http unless this is set; only a release URL
    # (Stable's or Beta's) that is itself http:// turns it on.
    http = any(v[k].startswith("http://") for k in ("KB_OTA_URL", "KB_OTA_BETA_URL"))
    lines = {"CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP": "CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP=y" if http else None}
    # Matter counts its root and aggregator among the dynamic endpoints,
    # next to one per unit and up to eight for outdoor temperature sensors;
    # without a unit limit the defaults' count applies.
    units = v["KB_MAX_UNITS"]
    sym = "CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT"
    lines[sym] = "%s=%d" % (sym, units + 2 + min(units, 8)) if units else None
    for key, (kind, sym, auto) in OPTIONS.items():
        if not sym:
            continue
        val = v[key]
        if auto is not None and val == auto:
            lines[sym] = None
        elif kind == "bool":
            lines[sym] = "%s=y" % sym if val else "# %s is not set" % sym
        elif kind == "int":
            lines[sym] = "%s=%d" % (sym, val)
        else:
            lines[sym] = quoted(sym, val)
    return lines


def patch_sdkconfig(path, lines):
    """Rewrite the header-owned symbols in an existing sdkconfig."""
    if not path or not path.exists():
        return False
    old = path.read_text(encoding="utf-8").splitlines()
    sym_of = re.compile(r"^(?:# )?(CONFIG_[A-Z0-9_]+)(?:=| is not set)")
    out, seen = [], set()
    for line in old:
        m = sym_of.match(line)
        if m and m.group(1) in lines:
            sym = m.group(1)
            seen.add(sym)
            if lines[sym] is not None:
                out.append(lines[sym])
            continue
        out.append(line)
    for sym, line in lines.items():
        if sym not in seen and line is not None:
            out.append(line)
    if out == old:
        return False
    write_if_changed(path, "\n".join(out) + "\n")
    return True


def write_if_changed(path, text):
    """Leave an unchanged file alone, so the build doesn't redo work."""
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists() and path.read_text(encoding="utf-8") == text:
        return
    fd, tmp = tempfile.mkstemp(dir=str(path.parent), prefix=".kb_config.")
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        f.write(text)
    os.replace(tmp, path)


HEAD = "Generated by tools/kb_config.py from config/user_config.h and its override; do not edit."


SECRETS = ("KB_WIFI_PASSWORD", "KB_MQTT_PASSWORD", "KB_HOTSPOT_PASSWORD")


def changed_options(v, defaults=DEFAULTS):
    """Names of the options that differ from the official values."""
    official = read_defines(defaults, defaults=True)
    return [k for k in OPTIONS if v[k] != official.get(k)]


def generate(out, sdkconfig=None, v=None, files=None, target=None, root=ROOT):
    if v is None:
        v, files = load()
    target = target or target_of(sdkconfig)
    check_key(v, target)
    out = Path(out)
    lines = dict(kconfig_lines(v), **signing_lines(v, target, root))

    frag = ["# " + HEAD] + [line for line in lines.values() if line is not None]
    write_if_changed(out / "kb_config.sdkconfig", "\n".join(frag) + "\n")
    patch_sdkconfig(Path(sdkconfig) if sdkconfig else None, lines)

    langs = split_list(v["KB_UI_LANGUAGES"])
    cm = ["# " + HEAD,
          "set(KB_CFG_MATTER %d)" % v["KB_MATTER"],
          'set(KB_CFG_UI_LANGUAGES "%s")' % ",".join(langs),
          'set(KB_CFG_UI_DEFAULT_LANGUAGE "%s")' % v["KB_UI_DEFAULT_LANGUAGE"],
          'set(KB_CFG_FILES "%s")' % ";".join(str(f) for f in files or [])]
    write_if_changed(out / "kb_config.cmake", "\n".join(cm) + "\n")

    h = ["// " + HEAD, "#pragma once", ""]
    for key, (kind, _sym, _auto) in OPTIONS.items():
        name = "KB_CFG_" + key[3:]
        if key in ("KB_OTA_CA_FILE", "KB_MQTT_CA_FILE"):
            h.append("#define %s %s" % (name.replace("_FILE", "_PEM"), c_string(read_pem(key, v[key]))))
        elif kind == "str":
            h.append("#define %s %s" % (name, c_string(v[key])))
        else:
            h.append("#define %s %d" % (name, v[key]))
    # Whether each address is the project's own: a bridge running somebody's
    # own build may go back to an official version from its channels.
    official = read_defines(DEFAULTS, defaults=True)
    for key, name in (("KB_OTA_URL", "OTA_OFFICIAL"), ("KB_OTA_BETA_URL", "OTA_BETA_OFFICIAL")):
        h.append("#define KB_CFG_%s %d" % (name, bool(v[key]) and v[key] == official[key]))
    # For the boot log: which options a custom build changed (names only).
    h.append("#define KB_CFG_CHANGED %s" % c_string(" ".join(changed_options(v))))
    write_if_changed(out / "kb_config_gen.h", "\n".join(h) + "\n")


def show(v, files):
    print("Read: " + ", ".join(str(Path(f).relative_to(ROOT)) if Path(f).is_relative_to(ROOT) else str(f) for f in files))
    changed = set(changed_options(v))
    for key in OPTIONS:
        val = v[key]
        if key in SECRETS and val:
            val = "(set)"
        print("%s %-24s %s" % ("*" if key in changed else " ", key,
                               json.dumps(val, ensure_ascii=False) if isinstance(val, str) else val))
    if changed:
        print("* differs from the official images")


# ---------------------------------------------------------------- selftest

def selftest():
    """Parse the tracked defaults, then edge cases of the override format."""
    v, files = load()
    assert v["KB_INT_DAIKIN"] == 1 and v["KB_UI_LANGUAGES"] == "", "user_config.h must keep the official defaults"
    brands = sum(k.startswith("KB_INT_") for k in OPTIONS)
    header = (ROOT / "components/kb_core/src/kb_core_priv.h").read_text(encoding="utf-8")
    room = int(re.search(r"#define KB_MAX_INTEGRATIONS (\d+)", header).group(1))
    assert brands <= room, "%d integrations, and kb_core registers %d: the last ones would be missing" % (brands, room)
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        ov = d / "user_config_override.h"

        def expect(text, ok, check=None):
            ov.write_text(text, encoding="utf-8")
            try:
                got, _ = load(DEFAULTS, ov)
            except ConfigError as e:
                if ok:
                    raise AssertionError("rejected %r: %s" % (text, e))
                return
            if not ok:
                raise AssertionError("accepted %r" % text)
            if check:
                assert check(got), "wrong value for %r" % text

        expect("", True)
        expect("#undef KB_INT_HITACHI\n#define KB_INT_HITACHI 0\n", True, lambda g: g["KB_INT_HITACHI"] == 0)
        expect("#define KB_INT_HITACHI 0\n", False)          # no #undef
        expect("#undef KB_NOPE\n", False)                     # unknown option
        expect("#undef KB_MAX_UNITS\n#define KB_MAX_UNITS 99\n", False)
        expect('#undef KB_OTA_URL\n#define KB_OTA_URL "https://ota.example/" \\\n  "kb/latest.json" // c\n', True,
               lambda g: g["KB_OTA_URL"] == "https://ota.example/kb/latest.json")
        expect('#undef KB_OTA_URL\n#define KB_OTA_URL "ftp://x"\n', False)
        expect('#undef KB_OTA_BETA_URL\n#define KB_OTA_BETA_URL "https://ota.example/kb/beta.json"\n', True,
               lambda g: g["KB_OTA_BETA_URL"] == "https://ota.example/kb/beta.json")
        expect('#undef KB_OTA_BETA_URL\n#define KB_OTA_BETA_URL "beta.json"\n', False)
        expect('#undef KB_USAGE_URL\n#define KB_USAGE_URL ""\n', True, lambda g: g["KB_USAGE_URL"] == "")
        expect('#undef KB_USAGE_URL\n#define KB_USAGE_URL "usage.example/v1"\n', False)
        expect('#undef KB_ONECTA_APP_URL\n#define KB_ONECTA_APP_URL ""\n', True, lambda g: g["KB_ONECTA_APP_URL"] == "")
        expect('#undef KB_ONECTA_APP_URL\n#define KB_ONECTA_APP_URL "onecta-app.json"\n', False)
        expect('/* #undef KB_INT_DAIKIN\n#define KB_INT_DAIKIN 0 */\n', True, lambda g: g["KB_INT_DAIKIN"] == 1)
        expect("".join("#undef %s\n#define %s 0\n" % (k, k) for k in OPTIONS if k.startswith("KB_INT_")),
               False)  # no brand left
        expect('#undef KB_UI_LANGUAGES\n#define KB_UI_LANGUAGES "xx-nope"\n', False)
        expect('#undef KB_WIFI_PASSWORD\n#define KB_WIFI_PASSWORD "secret12"\n', False)  # no SSID
        expect("int x;\n", False)

        # sdkconfig patching: owned lines replaced, automatic ones removed.
        sc = d / "sdkconfig"
        sc.write_text("CONFIG_A=1\nCONFIG_KB_INT_DAIKIN=y\nCONFIG_KB_MAX_UNITS=7\n", encoding="utf-8")
        v2 = dict(v, KB_INT_DAIKIN=0, KB_MAX_UNITS=0)
        generate(d / "out", sc, v2, files)
        text = sc.read_text(encoding="utf-8")
        assert "# CONFIG_KB_INT_DAIKIN is not set" in text and "CONFIG_KB_MAX_UNITS" not in text and "CONFIG_A=1" in text, text
        gen = (d / "out" / "kb_config_gen.h").read_text(encoding="utf-8")
        assert "#define KB_CFG_OTA_CA_PEM NULL" in gen and "#define KB_CFG_INT_DAIKIN 0" in gen, gen
        assert '#define KB_CFG_CHANGED "KB_INT_DAIKIN"' in gen, gen
        assert "CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP" not in text, text
        assert "CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT" not in text, text
        generate(d / "out2", sc, dict(v, KB_MAX_UNITS=30), files)
        text = sc.read_text(encoding="utf-8")
        assert "CONFIG_KB_MAX_UNITS=30" in text and "CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT=40" in text, text

        # Strings that need escaping reach C and sdkconfig intact.
        odd = 'a"b\\c $x #y \u00e9\u6c34'
        v3 = dict(v, KB_WIFI_SSID=odd, KB_FIRMWARE_NAME=odd, KB_OTA_URL="http://ota.example/r.json")
        generate(d / "out3", sc, v3, files)
        gen = (d / "out3" / "kb_config_gen.h").read_text(encoding="utf-8")
        assert '#define KB_CFG_WIFI_SSID "a\\"b\\\\c $x #y \u00e9\u6c34"' in gen, gen
        text = sc.read_text(encoding="utf-8")
        assert 'CONFIG_KB_FIRMWARE_NAME="a\\"b\\\\c $x #y \u00e9\u6c34"' in text, text
        assert "CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP=y" in text, text
        # Back to the official values: the owned lines go away again.
        generate(d / "out4", sc, v, files)
        text = sc.read_text(encoding="utf-8")
        assert "CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP" not in text and "CONFIG_KB_FIRMWARE_NAME" not in text, text

        # Signing keys are checked against the chip's scheme.
        ec = d / "ec.pem"
        ec.write_text("-----BEGIN EC PRIVATE KEY-----\nAAAA\n-----END EC PRIVATE KEY-----\n", encoding="ascii")
        check_key(dict(v, KB_SIGNING_KEY=str(ec)), "esp32")
        try:
            check_key(dict(v, KB_SIGNING_KEY=str(ec)), "esp32s3")
        except ConfigError:
            pass
        else:
            raise AssertionError("an ECDSA key passed for esp32s3")

        # Signed with the key there is, unsigned without one, decided again
        # each time for an sdkconfig that exists already.
        def signing(target, value=""):
            generate(d / "out5", sc, dict(v, KB_SIGNING_KEY=value), files, target, root=d)
            return sc.read_text(encoding="utf-8")

        text = signing("esp32")
        assert "# CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES is not set" in text, text
        assert 'CONFIG_SECURE_BOOT_VERIFICATION_KEY="%s"' % ECDSA_PUBLIC in text and "SIGNING_KEY=" not in text, text
        text = signing("esp32s3")
        assert "CONFIG_SECURE_BOOT_VERIFICATION_KEY" not in text and "SIGNED_BINARIES is not set" in text, text
        (d / "keys").mkdir()
        (d / KEY_FILES["ecdsa"]).write_text(ec.read_text(encoding="ascii"), encoding="ascii")
        text = signing("esp32")
        assert "CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=y" in text and "VERIFICATION_KEY" not in text, text
        assert 'CONFIG_SECURE_BOOT_SIGNING_KEY="%s"' % (d / KEY_FILES["ecdsa"]) in text, text
        assert "SIGNED_BINARIES is not set" in signing("esp32s3")  # the other scheme's key is still missing
        assert 'CONFIG_SECURE_BOOT_SIGNING_KEY="%s"' % ec in signing("esp32", str(ec))
        (d / KEY_FILES["ecdsa"]).unlink()
        assert "SIGNED_BINARIES is not set" in signing("esp32")

        # The way back to official versions is for the project's own channels.
        gen = (d / "out5" / "kb_config_gen.h").read_text(encoding="utf-8")
        assert "#define KB_CFG_OTA_OFFICIAL 1" in gen and "#define KB_CFG_OTA_BETA_OFFICIAL 1" in gen, gen
        generate(d / "out6", None, dict(v, KB_OTA_URL="https://ota.example/r.json", KB_OTA_BETA_URL=""), files)
        gen = (d / "out6" / "kb_config_gen.h").read_text(encoding="utf-8")
        assert "#define KB_CFG_OTA_OFFICIAL 0" in gen and "#define KB_CFG_OTA_BETA_OFFICIAL 0" in gen, gen
    for name, size in (("signing_key_ecdsa_public.bin", 64), ("signing_key_rsa3072_digest.bin", 32)):
        assert (CONFIG_DIR / "certs" / name).stat().st_size == size, name
    print("kb_config: selftest passed")


def main(argv=None):
    ap = argparse.ArgumentParser(description="Build options from config/user_config.h (Tasmota style).")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("show", help="print the options as the build will use them")
    q = sub.add_parser("get", help="print one option's value (for scripts)")
    q.add_argument("name")
    g = sub.add_parser("generate", help="write the build's files (run by CMake)")
    g.add_argument("--out", required=True)
    g.add_argument("--sdkconfig", help="the build's sdkconfig, rewritten when it exists")
    g.add_argument("--target", help="the chip, which decides the signing scheme")
    k = sub.add_parser("signing", help="say which key signs the images for a chip")
    k.add_argument("target")
    sub.add_parser("selftest", help="check the parser and the tracked defaults")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "show":
            show(*load())
        elif a.cmd == "get":
            v, _ = load()
            if a.name not in v:
                raise ConfigError("no option %s" % a.name)
            print(v[a.name])
        elif a.cmd == "signing":
            v, _ = load()
            check_key(v, a.target)
            key = signing_key(v, a.target)
            if key:
                print("Images are signed with %s." % (key.relative_to(ROOT) if key.is_relative_to(ROOT) else key))
            else:
                print("No signing key: the images are unsigned. A bridge installs them over the network while\n"
                      "Official Versions Only is off on its Firmware page (docs/guide/custom-builds.md#signing).")
        elif a.cmd == "generate":
            generate(a.out, a.sdkconfig, target=a.target)
        else:
            selftest()
    except ConfigError as e:
        print("kb_config: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
