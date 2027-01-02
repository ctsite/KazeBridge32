#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bundle the web UI into one gzipped HTML file.

    python3 tools/build_web.py [--out DIR] [--i18n DIR] [--langs CODES] [--default-lang CODE] [--warn-size]

Reads web/src/ and the language data in i18n/ (the registry languages.json
and the string tables ui/<code>.json, through tools/i18n.py), inlines the
CSS, the JavaScript, the browser tab's icon (site/assets/icon.svg), every
language's strings and what the page needs from the registry into one HTML
file, and writes DIR/index.html and
DIR/index.html.gz (default DIR: web/dist/). --langs builds in only the
listed languages (a custom build's KB_UI_LANGUAGES, from
config/user_config.h through the firmware build), and --default-lang
picks the one the page falls back to. The build fails when the
language data is inconsistent, a script uses a key no table has, or the
gzipped page is larger than 128 KB (only a warning with --warn-size, which
tools/i18n.py selftest uses).

Standard library only, so the firmware build needs nothing beyond the Python
that ESP-IDF already provides. Works from any working directory and writes
nothing outside DIR.
"""

import argparse
import base64
import gzip
import json
import os
import re
import sys
import urllib.parse
from pathlib import Path

# The shared language module; no bytecode cache in the source tree.
sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import i18n  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "web" / "src"
# The project's mark, the website's icon too.
ICON = ROOT / "site" / "assets" / "icon.svg"
# The same for a phone's home screen, drawn by tools/touch_icon.py.
TOUCH = SRC / "touch-icon.png"
DEFAULT_OUT = ROOT / "web" / "dist"

# 128 KB gzipped (user's decision, 2026-12-17, raised from 64 KB): the page is
# sent from flash, so its size costs no RAM, only flash and load time.
LIMIT = 131072
# Concatenated in this order inside one function scope.
JS_FILES = ("core.js", "views.js", "setup.js", "settings.js", "usage.js", "homescreen.js", "acctlink.js",
            "main.js")

# String lookups: t('key'), T(), tl(); tn('key', n) / Tn(), which pick
# key0 (when present) or the plural form's key (key1, keyN, keyFew...) by
# count; and te('prefix.', code), a family of keys chosen by a code the
# bridge reports.
LOOKUP = re.compile(r"\b(t|T|tl|tn|Tn|te)\(")
LITERAL = re.compile(r"'((?:[^'\\\n]|\\.)*)'")
# 'rr.' + code anywhere: a family of keys chosen at run time.
FAMILY = re.compile(r"'([a-z][A-Za-z0-9]*\.)'\s*\+")
# Keys handed to helpers (steps('stepsHk'), ago('agoAt', s)) count as used,
# with the suffixes those helpers add.
SUFFIXES = ("", "0", "S", "M", "H") + tuple(i18n.PLURAL_SUFFIX.values())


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


def first_arg(src, i):
    """The text of a call's first argument, from just after its '('."""
    depth, j, quote = 0, i, None
    while j < len(src):
        c = src[j]
        if quote:
            if c == "\\":
                j += 2
                continue
            if c == quote:
                quote = None
        elif c in "'\"`":
            quote = c
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            if depth == 0:
                break
            depth -= 1
        elif c == "," and depth == 0:
            break
        j += 1
    return src[i:j]


def lookup_keys(arg):
    """The literals of a lookup's first argument that name keys: the whole
    argument or a branch of ?:, as (literal, is_prefix). Comparison
    operands, defaults after ||, and everything after a prefix's '+' are
    not keys."""
    out = []
    for m in LITERAL.finditer(arg):
        before = arg[:m.start()].rstrip()
        after = arg[m.end():].lstrip()
        if any(p for _, p in out):
            break
        if re.search(r"(===|!==|==|!=|\|\||&&|\+|\()$", before) or re.match(r"(===|!==|==|!=)", after):
            continue
        out.append((m.group(1), after.startswith("+")))
    return out


def check_keys(sources, table):
    """Every key a script asks for exists, and every key is asked for."""
    used, errors = set(), []
    for name, src in sources:
        for m in LOOKUP.finditer(src):
            plural = m.group(1) in ("tn", "Tn")
            for key, prefix in lookup_keys(first_arg(src, m.end())):
                prefix = prefix or m.group(1) == "te"
                if prefix:
                    hits = [k for k in table if k.startswith(key)]
                    if not hits:
                        errors.append("%s: no key starts with %r" % (name, key))
                    used.update(hits)
                elif plural:
                    if key + "N" not in table:
                        errors.append("%s: missing key %sN" % (name, key))
                    used.update(k for k in [key + "0"] + [key + s for s in i18n.PLURAL_SUFFIX.values()]
                                if k in table)
                elif key in table:
                    used.add(key)
                else:
                    errors.append("%s: missing key %s" % (name, key))
        for m in FAMILY.finditer(src):
            used.update(k for k in table if k.startswith(m.group(1)))
        for m in LITERAL.finditer(src):
            used.update(k for k in (m.group(1) + s for s in SUFFIXES) if k in table)
    for key in sorted(set(table) - used):
        errors.append("key %s is not used by any script" % key)
    return errors


def js_literal(value, sort_keys=True):
    text = json.dumps(value, ensure_ascii=False, separators=(",", ":"), sort_keys=sort_keys)
    # Safe inside <script>, and in engines older than ES2019.
    return (text.replace("<", "\\u003c")
                .replace(" ", "\\u2028")
                .replace(" ", "\\u2029"))


def js_literal_ordered(value):
    return js_literal(value, sort_keys=False)


def subset(reg, strings, langs=None, default=None):
    """Keep only some languages, in the registry's (menu) order.

    Every table was checked against the others already, so any of them can
    be the page's default. The default is `default`, else the registry's
    when it is kept, else the first one listed.
    """
    codes = [lang["code"] for lang in reg["languages"]]
    langs = [c for c in (langs or []) if c] or codes
    unknown = [c for c in langs if c not in codes]
    if unknown:
        raise BuildError("--langs: %s not in languages.json (%s)" % (", ".join(unknown), ", ".join(codes)))
    if default and default not in langs:
        raise BuildError("--default-lang: %s is not one of the languages built in" % default)
    default = default or (reg["default"] if reg["default"] in langs else langs[0])
    keep = [lang for lang in reg["languages"] if lang["code"] in langs]
    reg = dict(reg, languages=keep, default=default, by_code={lang["code"]: lang for lang in keep})
    return reg, {c: strings[c] for c in langs}


def icon_uri(svg):
    """The icon as a data: URI, so that the page stays one file."""
    svg = re.sub(r"<!--.*?-->", "", svg, flags=re.S)
    svg = re.sub(r">\s+<", "><", svg.strip()).replace('"', "'")
    return "data:image/svg+xml," + urllib.parse.quote(svg, safe=" =:/'(),;")


def touch_uri(png):
    """The home screen icon, in the page too. Phones take no SVG there."""
    return "data:image/png;base64," + base64.b64encode(png).decode("ascii")


def build(i18n_dir=i18n.I18N_DIR, langs=None, default_lang=None):
    try:
        reg = i18n.load_registry(i18n_dir)
        strings = i18n.load_ui(reg, i18n_dir)
    except i18n.I18nError as e:
        raise BuildError("language data:\n  %s" % e)
    # Keys are checked against the registry's default table, which every
    # other table matches, before languages are left out.
    keys_table = strings[reg["default"]]
    reg, strings = subset(reg, strings, langs, default_lang)
    default = reg["default"]
    template = read(SRC / "index.html")
    css = read(SRC / "style.css")
    if css.count("/*@FONTS@*/") != 1:
        raise BuildError("style.css must contain /*@FONTS@*/ exactly once")
    css = minify_css(css.replace("/*@FONTS@*/", i18n.font_css(reg)))

    sources = [(name, read(SRC / name)) for name in JS_FILES]
    errors = check_keys(sources, keys_table)
    if errors:
        raise BuildError("string keys (the default table in i18n/ui/):\n  %s" % "\n  ".join(errors))
    parts = [minify_js(name, src) for name, src in sources]
    # The registry's part the page needs, then the tables. Object keys keep
    # the registry's order, which is the language menu's order.
    head = ("var LANG_DEFAULT=%s,LANGS=%s,DETECT=%s,TEXT_SCRIPTS=%s,I18N=%s;"
            % (js_literal(default), js_literal_ordered(i18n.page_languages(reg)),
               js_literal(i18n.detect_table(reg)), js_literal(i18n.text_scripts(reg)),
               js_literal(strings)))
    js = ("(function(){\"use strict\";\n" + head + "\n"
          + "\n".join(parts) + "\n})();")

    html = re.sub(r">\s+<", "><", template.strip())
    if html.count('<html lang="@LANG@">') != 1:
        raise BuildError('index.html must start with <html lang="@LANG@">')
    html = html.replace('<html lang="@LANG@">', '<html lang="%s">' % reg["by_code"][default]["html"])
    for marker, body in (("@ICON@", icon_uri(read(ICON))), ("@TOUCH@", touch_uri(TOUCH.read_bytes())), ("/*@CSS@*/", css), ("/*@JS@*/", js)):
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
    ap.add_argument("--i18n", default=str(i18n.I18N_DIR),
                    help="language data directory (default: i18n)")
    ap.add_argument("--langs", default="",
                    help="comma- or space-separated language codes to build in (default: all)")
    ap.add_argument("--default-lang", default="",
                    help="the language the page falls back to (default: the registry's, if built in)")
    ap.add_argument("--warn-size", action="store_true",
                    help="only warn when the page is over the budget")
    args = ap.parse_args(argv)
    try:
        raw, packed = build(Path(args.i18n), re.split(r"[\s,]+", args.langs.strip()) if args.langs.strip() else None,
                            args.default_lang or None)
    except (BuildError, OSError) as e:
        print("build_web: error: %s" % e, file=sys.stderr)
        return 1
    print("build_web: index.html %d bytes, gzip %d bytes (%.1f%% of %d)"
          % (len(raw), len(packed), 100.0 * len(packed) / LIMIT, LIMIT))
    if len(packed) > LIMIT:
        print("build_web: %s: the gzipped page is over the %d byte budget"
              % ("warning" if args.warn_size else "error", LIMIT), file=sys.stderr)
        if not args.warn_size:
            return 1
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    write_if_changed(out / "index.html", raw)
    write_if_changed(out / "index.html.gz", packed)
    return 0


if __name__ == "__main__":
    sys.exit(main())
