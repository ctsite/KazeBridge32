#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bundle the web UI into one gzipped HTML file.

    python3 tools/build_web.py [--out DIR]

Reads web/src/ and web/i18n/, inlines the CSS, the JavaScript and the three
string tables into one HTML file, and writes DIR/index.html and
DIR/index.html.gz (default DIR: web/dist/). The build fails when a string
table is inconsistent or the gzipped page is larger than 64 KB.

Standard library only, so the firmware build needs nothing beyond the Python
that ESP-IDF already provides. Works from any working directory and writes
nothing outside DIR.
"""

import argparse
import gzip
import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "web" / "src"
I18N = ROOT / "web" / "i18n"
DEFAULT_OUT = ROOT / "web" / "dist"

LIMIT = 65536
LANGS = ("en", "zh-Hant", "ja")
# Concatenated in this order inside one function scope.
JS_FILES = ("core.js", "views.js", "setup.js", "settings.js", "main.js")

PLACEHOLDER = re.compile(r"\{(\w+)\}")
# t('key') and tn('key', n): literal keys the scripts look up. tn() picks
# key1 or keyN (and key0 when present).
T_CALL = re.compile(r"\b(?:t|T|tl)\(\s*'([A-Za-z0-9_.]+)'\s*[,)]")
TN_CALL = re.compile(r"\b(?:tn|Tn)\(\s*'([A-Za-z0-9_.]+)'\s*,")


class BuildError(Exception):
    pass


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def minify_css(css):
    css = re.sub(r"/\*.*?\*/", "", css, flags=re.S)
    css = re.sub(r"\s+", " ", css)
    css = re.sub(r"\s*([{};,>])\s*", r"\1", css)
    css = re.sub(r":\s+", ":", css)
    return css.replace(";}", "}").strip()


def minify_js(name, src):
    """Drop indentation, blank lines and whole-line comments, nothing else.

    Lines stay separate, so automatic semicolon insertion is unaffected, and
    nothing inside a line is touched, so strings such as "http://" are safe.
    Multi-line template literals would be changed by this, so they are
    rejected.
    """
    out = []
    in_comment = False
    for n, line in enumerate(src.splitlines(), 1):
        s = line.strip()
        if in_comment:
            if "*/" in s:
                if not s.endswith("*/"):
                    raise BuildError("%s:%d: code after a block comment" % (name, n))
                in_comment = False
            continue
        if not s or s.startswith("//"):
            continue
        if s.startswith("/*"):
            if "*/" in s[2:]:
                if not s.endswith("*/"):
                    raise BuildError("%s:%d: code after a block comment" % (name, n))
            else:
                in_comment = True
            continue
        if len(re.findall(r"(?<!\\)`", s)) % 2:
            raise BuildError("%s:%d: multi-line template literal" % (name, n))
        if re.search(r"</script", s, re.I):
            raise BuildError("%s:%d: '</script' inside the script" % (name, n))
        out.append(s)
    return "\n".join(out)


def placeholders(value):
    items = value if isinstance(value, list) else [value]
    return sorted(set(PLACEHOLDER.findall(" ".join(items))))


def load_strings():
    tables = {}
    for lang in LANGS:
        path = I18N / (lang + ".json")
        try:
            tables[lang] = json.loads(read(path))
        except ValueError as e:
            raise BuildError("%s: %s" % (path.name, e))
    errors = []
    for lang, table in tables.items():
        for key, value in table.items():
            ok = isinstance(value, str) or (
                isinstance(value, list) and all(isinstance(v, str) for v in value))
            if not ok:
                errors.append("%s: %s: value must be a string or a list of strings" % (lang, key))
    base = tables["en"]
    for lang in LANGS[1:]:
        table = tables[lang]
        for key in sorted(set(base) - set(table)):
            errors.append("%s: missing key %s" % (lang, key))
        for key in sorted(set(table) - set(base)):
            errors.append("%s: key %s is not in en" % (lang, key))
        for key in sorted(set(base) & set(table)):
            a, b = base[key], table[key]
            if isinstance(a, list) != isinstance(b, list) or (
                    isinstance(a, list) and len(a) != len(b)):
                errors.append("%s: %s: shape differs from en" % (lang, key))
            elif placeholders(a) != placeholders(b):
                errors.append("%s: %s: placeholders %s, en has %s"
                              % (lang, key, placeholders(b), placeholders(a)))
    if errors:
        raise BuildError("string tables:\n  " + "\n  ".join(errors))
    return tables


def js_literal(value):
    text = json.dumps(value, ensure_ascii=False, separators=(",", ":"), sort_keys=True)
    # Safe inside <script>, and in engines older than ES2019.
    return (text.replace("<", "\\u003c")
                .replace(" ", "\\u2028")
                .replace(" ", "\\u2029"))


def build():
    template = read(SRC / "index.html")
    css = minify_css(read(SRC / "style.css"))
    strings = load_strings()

    parts = []
    used = set()
    for name in JS_FILES:
        src = read(SRC / name)
        used.update(T_CALL.findall(src))
        for key in TN_CALL.findall(src):
            used.update((key + "1", key + "N"))
        parts.append(minify_js(name, src))
    missing = sorted(k for k in used if k not in strings["en"])
    if missing:
        raise BuildError("keys used in the scripts but missing from en.json: " + ", ".join(missing))
    js = ("(function(){\"use strict\";\nvar I18N=" + js_literal(strings) + ";\n"
          + "\n".join(parts) + "\n})();")

    html = re.sub(r">\s+<", "><", template.strip())
    for marker, body in (("/*@CSS@*/", css), ("/*@JS@*/", js)):
        if html.count(marker) != 1:
            raise BuildError("index.html must contain %s exactly once" % marker)
        html = html.replace(marker, body)
    raw = html.encode("utf-8")
    packed = gzip.compress(raw, compresslevel=9, mtime=0)
    return raw, packed


def write_if_changed(path, data):
    if path.exists() and path.read_bytes() == data:
        return
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(str(tmp), str(path))


def main(argv=None):
    ap = argparse.ArgumentParser(description="Bundle the web UI into one gzipped HTML file.")
    ap.add_argument("--out", default=str(DEFAULT_OUT),
                    help="output directory (default: web/dist)")
    args = ap.parse_args(argv)
    try:
        raw, packed = build()
    except (BuildError, OSError) as e:
        print("build_web: error: %s" % e, file=sys.stderr)
        return 1
    print("build_web: index.html %d bytes, gzip %d bytes (%.1f%% of %d)"
          % (len(raw), len(packed), 100.0 * len(packed) / LIMIT, LIMIT))
    if len(packed) > LIMIT:
        print("build_web: error: the gzipped page is over the %d byte budget" % LIMIT,
              file=sys.stderr)
        return 1
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    write_if_changed(out / "index.html", raw)
    write_if_changed(out / "index.html.gz", packed)
    return 0


if __name__ == "__main__":
    sys.exit(main())
