#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The project's languages and translated text, kept as data in i18n/.

    python3 tools/i18n.py check
        Check the language registry, the web UI string tables and the site
        text, and that no code names a language itself.
    python3 tools/i18n.py stats
        Show what each language adds to the gzipped web page.
    python3 tools/i18n.py pseudo --out DIR [--code CODE]
        Copy i18n/ to DIR plus one machine-made language (accented English),
        for spotting text that bypasses the string tables.
    python3 tools/i18n.py selftest
        Prove that a language is added by data alone: build the web page and
        the site from a pseudo copy and check the new language reaches both,
        with no file in the repository changed.

i18n/languages.json is the registry: every language with its code, names,
browser-language rules, fonts and site paths (see i18n/README.md).
tools/build_web.py, tools/build_site.py and tools/mock_server.py read it
through this module, so adding a language never means editing code.

Standard library only, like the other build tools.
"""

import argparse
import gzip
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
I18N_DIR = ROOT / "i18n"

# A language code as the bridge stores it (ui.lang): a BCP 47 language tag,
# at most 15 characters. The firmware checks the same rule
# (kb_settings_lang_valid), so it never needs the list of languages.
CODE_RE = re.compile(r"^[a-z]{2,3}(-[A-Za-z0-9]{1,8})*$")
CODE_MAX = 15

PLACEHOLDER = re.compile(r"\{(\w+)\}")

# CLDR plural categories and the key suffix of each form, as tn() in
# web/src/core.js reads them. A language lists the categories its count
# strings have ("plural"); "other" is always there.
PLURAL_SUFFIX = {"zero": "Zero", "one": "1", "two": "Two", "few": "Few", "many": "Many", "other": "N"}

# Files that must not name a language: everything that reads the registry
# instead. The default language may still appear where text is English by
# project rule (logs, diagnostics), so only the others are searched for.
LINTED = (
    "web/src/*.js", "web/src/*.css", "web/src/*.html",
    "site/assets/*.js", "site/assets/*.css",
    "tools/*.py",
    "components/kb_web/src/*.c", "components/kb_settings/src/*.c",
)


# Files that must hold no text in a language: firmware and page sources.
# UI text lives in i18n/ui/, and a vendor's words in its integration's
# vocabulary (components/kb_int_panasonic/vocab/). Han, kana, hangul and
# full-width forms are searched for; other scripts would need adding here.
TEXT_FREE = (
    "components/**/*.c", "components/**/*.h", "components/**/*.cpp",
    "main/*.c", "main/*.h",
    "web/src/*.js", "web/src/*.css", "site/assets/*.js", "site/assets/*.css",
)
TEXT = re.compile("[\u3000-\u303f\u3040-\u30ff\u3400-\u4dbf\u4e00-\u9fff\uac00-\ud7af\uff00-\uffef]")


class I18nError(Exception):
    pass


# A key written twice would quietly replace the first string by the second.
def once(pairs):
    d = dict(pairs)
    if len(d) != len(pairs):
        keys = [k for k, _ in pairs]
        raise ValueError("written twice: " + ", ".join(sorted({k for k in keys if keys.count(k) > 1})))
    return d


def read_json(path):
    try:
        with open(path, encoding="utf-8") as f:
            return json.load(f, object_pairs_hook=once)
    except OSError as e:
        raise I18nError("%s: %s" % (path, e.strerror))
    except ValueError as e:
        raise I18nError("%s: %s" % (path, e))


# ---------------------------------------------------------------- registry

LANG_FIELDS = {
    "code": str, "label": str, "name": str, "html": str, "match": list, "plural": list,
    "han_text": str, "cjk": bool, "font": str, "site": dict,
}
SITE_FIELDS = {"dir": str, "hreflang": str, "og_locale": str, "phrase_breaks": bool}


def load_registry(base=I18N_DIR):
    """Read and check languages.json. Returns the registry with "by_code"."""
    base = Path(base)
    reg = read_json(base / "languages.json")
    errors = []
    langs = reg.get("languages")
    if not isinstance(langs, list) or not langs:
        raise I18nError("languages.json: no languages")
    seen, prefixes, dirs = set(), {}, {}
    for i, lang in enumerate(langs):
        where = "languages.json: languages[%d]" % i
        if not isinstance(lang, dict):
            errors.append("%s: not an object" % where)
            continue
        for field, kind in LANG_FIELDS.items():
            if not isinstance(lang.get(field), kind):
                errors.append("%s: %s must be a %s" % (where, field, kind.__name__))
        code = lang.get("code", "")
        if not isinstance(code, str):
            continue
        where = "languages.json: %s" % code
        if not CODE_RE.match(code) or len(code) > CODE_MAX:
            errors.append("%s: not a language code of at most %d characters" % (where, CODE_MAX))
        if code in seen:
            errors.append("%s: listed twice" % where)
        seen.add(code)
        for p in lang.get("match") or []:
            if not isinstance(p, str) or p != p.lower() or not p:
                errors.append("%s: match prefix %r must be lowercase text" % (where, p))
            elif p in prefixes:
                errors.append("%s: match prefix %r is also %s's" % (where, p, prefixes[p]))
            else:
                prefixes[p] = code
        plural = lang.get("plural")
        if isinstance(plural, list) and ("other" not in plural or any(c not in PLURAL_SUFFIX for c in plural)):
            errors.append("%s: plural lists CLDR categories (%s) and must include other"
                          % (where, ", ".join(PLURAL_SUFFIX)))
        site = lang.get("site")
        if isinstance(site, dict):
            for field, kind in SITE_FIELDS.items():
                if not isinstance(site.get(field), kind):
                    errors.append("%s: site.%s must be a %s" % (where, field, kind.__name__))
            d = site.get("dir")
            if isinstance(d, str):
                if d and not re.match(r"^[A-Za-z0-9-]+/$", d):
                    errors.append("%s: site.dir must be empty or one folder name ending in /" % where)
                if d in dirs:
                    errors.append("%s: site.dir %r is also %s's" % (where, d, dirs[d]))
                dirs[d] = code
    if reg.get("default") not in seen:
        errors.append("languages.json: default %r is not a listed language" % reg.get("default"))
    by_code = {lang["code"]: lang for lang in langs if isinstance(lang, dict) and "code" in lang}
    default = by_code.get(reg.get("default"))
    if default and default.get("site", {}).get("dir") != "":
        errors.append("languages.json: the default language's site.dir must be empty")
    for lang in langs:
        if isinstance(lang, dict) and lang.get("han_text") and not CODE_RE.match(lang["han_text"]):
            errors.append("languages.json: %s: han_text is not a language code" % lang.get("code"))
    for s in reg.get("text_scripts") or []:
        if not isinstance(s, dict) or not isinstance(s.get("chars"), str) or not (
                s.get("lang") is None or isinstance(s.get("lang"), str)):
            errors.append("languages.json: text_scripts entries are {\"chars\", \"lang\"}")
    if errors:
        raise I18nError("\n  ".join(errors))
    reg["by_code"] = by_code
    for tag, want in (reg.get("detect_tests") or {}).items():
        got = detect(reg, tag)
        if got != want:
            errors.append("languages.json: detect_tests: %r gives %s, expected %s" % (tag, got, want))
    if errors:
        raise I18nError("\n  ".join(errors))
    return reg


def codes(reg):
    return [lang["code"] for lang in reg["languages"]]


def detect_table(reg):
    """[[prefix, code], ...], longest prefix first: the browser's first
    language tag, lowercased, takes the first entry it starts with."""
    rows = [[p, lang["code"]] for lang in reg["languages"] for p in lang["match"]]
    return sorted(rows, key=lambda r: (-len(r[0]), r[0]))


def detect(reg, tag):
    tag = (tag or "").lower()
    for prefix, code in detect_table(reg):
        if tag.startswith(prefix):
            return code
    return reg["default"]


def font_css(reg):
    """One font rule per language, for the web page."""
    return "\n".join(":lang(%s) { font-family: %s; }" % (lang["code"], lang["font"])
                     for lang in reg["languages"])


def page_languages(reg):
    """What the web page needs to know about each language, in menu order."""
    return {lang["code"]: {"label": lang["label"], "name": lang["name"], "html": lang["html"],
                           "han": lang["han_text"], "site": (lang.get("site") or {}).get("dir", "")}
            for lang in reg["languages"]}


def text_scripts(reg):
    return [[s["chars"], s["lang"]] for s in reg.get("text_scripts") or []]


# ---------------------------------------------------------------- web UI strings

def placeholders(value):
    items = value if isinstance(value, list) else [value]
    return sorted(set(PLACEHOLDER.findall(" ".join(items))))


def plural_stems(table):
    """Count strings of the default table: stems with an other (N) form and
    at least one more form."""
    return {k[:-1] for k in table if k.endswith("N") and any(
        k[:-1] + suf in table for suf in PLURAL_SUFFIX.values() if suf != "N")}


def load_ui(reg, base=I18N_DIR):
    """Read ui/<code>.json for every language and check them against the
    default language: same keys, same shapes, same placeholders. Count
    strings have the forms of the language's plural categories instead."""
    base = Path(base)
    tables = {code: read_json(base / "ui" / (code + ".json")) for code in codes(reg)}
    errors = []
    for code, table in tables.items():
        if not isinstance(table, dict):
            errors.append("ui/%s.json: not an object" % code)
            continue
        for key, value in table.items():
            ok = isinstance(value, str) or (
                isinstance(value, list) and all(isinstance(v, str) for v in value))
            if not ok:
                errors.append("ui/%s.json: %s: value must be a string or a list of strings" % (code, key))
    if errors:
        raise I18nError("\n  ".join(errors))
    ref = reg["default"]
    base_table = tables[ref]
    stems = plural_stems(base_table)
    forms = {stem + suf: stem for stem in stems for suf in PLURAL_SUFFIX.values()}
    plain = [k for k in base_table if k not in forms]
    for code, table in tables.items():
        cats = reg["by_code"][code]["plural"]
        want = set(plain) | {stem + PLURAL_SUFFIX[c] for stem in stems for c in cats}
        for key in sorted(want - set(table)):
            errors.append("ui/%s.json: missing key %s" % (code, key))
        for key in sorted(set(table) - want):
            why = "a plural form %s has no (plural: %s)" % (code, ", ".join(cats)) if key in forms else "not in %s" % ref
            errors.append("ui/%s.json: key %s is %s" % (code, key, why))
        for key in sorted(want & set(table)):
            if key in forms:
                # Any placeholder of the default's other form, which may
                # leave out {n}: "1 error today".
                other = set(placeholders(base_table[forms[key] + "N"]))
                mine = set(placeholders(table[key]))
                if not mine <= other or not other - {"n"} <= mine:
                    errors.append("ui/%s.json: %s: placeholders %s, %s has %s"
                                  % (code, key, sorted(mine), forms[key] + "N", sorted(other)))
                continue
            if code == ref:
                continue
            a, b = base_table[key], table[key]
            if isinstance(a, list) != isinstance(b, list) or (
                    isinstance(a, list) and len(a) != len(b)):
                errors.append("ui/%s.json: %s: shape differs from %s" % (code, key, ref))
            elif placeholders(a) != placeholders(b):
                errors.append("ui/%s.json: %s: placeholders %s, %s has %s"
                              % (code, key, placeholders(b), ref, placeholders(a)))
    if errors:
        raise I18nError("\n  ".join(errors))
    return tables


# ---------------------------------------------------------------- site text

# site.json's "@ui" block: site keys whose text is the web UI's, by UI key,
# so the site and the page say the same thing in the same words. A value is
# a UI key, a list of them, or {"key": ..., "args": {...}} to fill the UI
# string's placeholders.
SHARED = "@ui"


def shared_value(spec, table, where):
    if isinstance(spec, str):
        if spec not in table:
            raise I18nError("site.json: %s: no UI key %r" % (where, spec))
        value = table[spec]
        if placeholders(value):
            raise I18nError("site.json: %s: UI key %r has placeholders %s; give them as args"
                            % (where, spec, placeholders(value)))
        return value
    if isinstance(spec, list):
        return [shared_value(s, table, "%s[%d]" % (where, i)) for i, s in enumerate(spec)]
    if isinstance(spec, dict) and set(spec) == {"key", "args"} and isinstance(spec["args"], dict):
        value = table.get(spec["key"])
        if not isinstance(value, str):
            raise I18nError("site.json: %s: no UI string %r" % (where, spec["key"]))
        missing = set(placeholders(value)) - set(spec["args"])
        if missing:
            raise I18nError("site.json: %s: args lack %s for %r" % (where, sorted(missing), spec["key"]))
        return PLACEHOLDER.sub(lambda m: str(spec["args"].get(m.group(1), m.group(0))), value)
    raise I18nError("site.json: %s: a shared value is a UI key, a list of them or {key, args}" % where)


def load_site(reg, base=I18N_DIR):
    """Read site.json: one block per language, with the default language's
    keys, shapes and placeholders, plus the keys of its "@ui" block, whose
    text comes from each language's UI table."""
    text = read_json(Path(base) / "site.json")
    ref = reg["default"]
    shared = text.pop(SHARED, {})
    if not isinstance(shared, dict):
        raise I18nError("site.json: %s must be an object" % SHARED)

    def walk(a, b, where):
        if type(a) is not type(b):
            raise I18nError("site.json: %s is a %s in %s" % (where, type(a).__name__, ref))
        if isinstance(a, dict):
            if set(a) != set(b):
                raise I18nError("site.json: %s: keys differ from %s: %s" % (where, ref, sorted(set(a) ^ set(b))))
            for k in a:
                walk(a[k], b[k], "%s.%s" % (where, k))
        elif isinstance(a, list):
            if len(a) != len(b):
                raise I18nError("site.json: %s: %d items, %s has %d" % (where, len(b), ref, len(a)))
            for i, (x, y) in enumerate(zip(a, b)):
                walk(x, y, "%s[%d]" % (where, i))
        elif isinstance(a, str):
            if set(PLACEHOLDER.findall(a)) != set(PLACEHOLDER.findall(b)):
                raise I18nError("site.json: %s: placeholders differ from %s" % (where, ref))

    for code in codes(reg):
        if code not in text:
            raise I18nError("site.json: no %r block" % code)
        walk(text[ref], text[code], code)
    for code in sorted(set(text) - set(codes(reg))):
        raise I18nError("site.json: block %r is not a language in languages.json" % code)
    if shared:
        ui = load_ui(reg, base)
        for code in codes(reg):
            both = sorted(set(shared) & set(text[code]))
            if both:
                raise I18nError("site.json: %s: %s come from the UI (%s), not from this block" % (code, both, SHARED))
            for key, spec in shared.items():
                text[code][key] = shared_value(spec, ui[code], "%s.%s" % (SHARED, key))
    return text


# ---------------------------------------------------------------- lint

def lint_code(reg, root=ROOT):
    """Code must not name a language: the registry does."""
    needles = []
    for lang in reg["languages"]:
        if lang["code"] != reg["default"]:
            for q in ("'", '"'):
                needles.append(q + lang["code"] + q)
            needles.append(":lang(" + lang["code"])
            needles.append(":lang(" + lang["html"])
        for word in (lang["name"], lang["label"]):
            if not word.isascii():
                needles.append(word)
    me = Path(__file__).resolve()
    errors = []
    for pattern in LINTED:
        for path in sorted(root.glob(pattern)):
            if path.resolve() == me:
                continue
            for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                for needle in needles:
                    if needle in line:
                        errors.append("%s:%d: names a language (%s); read it from i18n/languages.json"
                                      % (path.relative_to(root), n, needle))
    if errors:
        raise I18nError("\n  ".join(errors))


def lint_text(root=ROOT):
    """Firmware and page sources hold no text in a language: data does."""
    errors = []
    for pattern in TEXT_FREE:
        for path in sorted(root.glob(pattern)):
            for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                if TEXT.search(line):
                    errors.append("%s:%d: text in a language; UI text goes in i18n/ui/, a vendor's words "
                                  "in its vocabulary file" % (path.relative_to(root), n))
    if errors:
        raise I18nError("\n  ".join(errors))


def check(base=I18N_DIR):
    reg = load_registry(base)
    load_ui(reg, base)
    load_site(reg, base)
    lint_code(reg)
    lint_text()
    return reg


# ---------------------------------------------------------------- pseudo language

_PLAIN = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
_ACCENT = "àƀçđéƒĝĥíĵķļɱñóþǫŕšţúṽŵẋýžÀƁÇĐÉƑĜĤÍĴĶĻṀÑÓÞǪŔŠŢÚṼŴẊÝŽ"
assert len(_PLAIN) == len(_ACCENT)
_ACCENTS = str.maketrans(_PLAIN, _ACCENT)
# Kept as they are: {placeholders}, `code`, link targets, entities, \n.
_KEEP = re.compile(r"\{\w+\}|`[^`]*`|\]\([^)]*\)|&\w+;|\n")


def pseudo_text(s):
    out, pos = [], 0
    for m in _KEEP.finditer(s):
        out.append(s[pos:m.start()].translate(_ACCENTS))
        out.append(m.group(0))
        pos = m.end()
    out.append(s[pos:].translate(_ACCENTS))
    return "⟦" + "".join(out) + "⟧" if s else s


def pseudo_value(v):
    if isinstance(v, str):
        return pseudo_text(v)
    if isinstance(v, list):
        return [pseudo_value(x) for x in v]
    if isinstance(v, dict):
        return {k: pseudo_value(x) for k, x in v.items()}
    return v


def pseudo(out, code="en-XA", base=I18N_DIR):
    """Copy base to out and add one language made from the default one."""
    base, out = Path(base), Path(out)
    reg = load_registry(base)
    if code in reg["by_code"]:
        raise I18nError("%s is already a language" % code)
    if out.exists():
        shutil.rmtree(str(out))
    shutil.copytree(str(base), str(out))
    raw = read_json(base / "languages.json")
    ref = reg["by_code"][reg["default"]]
    raw["languages"].append({
        "code": code, "label": code.upper(), "name": pseudo_text("Pseudo") + " " + code,
        "html": code, "match": [code.lower()], "plural": ref["plural"], "han_text": ref["han_text"], "cjk": False,
        "font": ref["font"], "site": {"dir": code + "/", "hreflang": code, "og_locale": code.replace("-", "_"), "phrase_breaks": False},
    })
    raw.setdefault("detect_tests", {})[code] = code
    (out / "languages.json").write_text(json.dumps(raw, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    ui = read_json(base / "ui" / (reg["default"] + ".json"))
    (out / "ui" / (code + ".json")).write_text(
        json.dumps(pseudo_value(ui), ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    site = read_json(base / "site.json")
    site[code] = pseudo_value(site[reg["default"]])
    (out / "site.json").write_text(json.dumps(site, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    load_registry(out)
    return out


# ---------------------------------------------------------------- stats

def stats(base=I18N_DIR):
    """Gzipped bytes each language's table adds to the web page, measured by
    leaving it out."""
    reg = load_registry(base)
    tables = load_ui(reg, base)

    def size(ts):
        text = json.dumps(ts, ensure_ascii=False, separators=(",", ":"), sort_keys=True)
        return len(gzip.compress(text.encode("utf-8"), compresslevel=9, mtime=0))

    whole = size(tables)
    rows = []
    for code in tables:
        rest = {c: t for c, t in tables.items() if c != code}
        rows.append((code, whole - size(rest)))
    return whole, rows


# ---------------------------------------------------------------- selftest

def git_status():
    try:
        r = subprocess.run(["git", "-C", str(ROOT), "status", "--porcelain"],
                           stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=True)
        return r.stdout
    except (OSError, subprocess.CalledProcessError):
        return None


def selftest(code="en-XA"):
    before = git_status()
    tmp = Path(tempfile.mkdtemp(prefix="kb-i18n-"))
    try:
        data = pseudo(tmp / "i18n", code)
        tools = ROOT / "tools"
        for cmd in ([sys.executable, "-B", str(tools / "build_web.py"), "--i18n", str(data),
                     "--out", str(tmp / "web"), "--warn-size"],
                    [sys.executable, "-B", str(tools / "build_site.py"), "--i18n", str(data),
                     "--out", str(tmp / "site")]):
            r = subprocess.run(cmd)
            if r.returncode:
                raise I18nError("%s failed with the pseudo language" % Path(cmd[2]).name)
        page = (tmp / "web" / "index.html").read_text(encoding="utf-8")
        if '"%s"' % code not in page or pseudo_text("Back") not in page:
            raise I18nError("the web page does not offer %s" % code)
        site_page = tmp / "site" / (code + "/") / "index.html"
        if not site_page.exists() or 'lang="%s"' % code not in site_page.read_text(encoding="utf-8"):
            raise I18nError("the site has no %s pages" % code)
        home = (tmp / "site" / "index.html").read_text(encoding="utf-8")
        if 'hreflang="%s"' % code not in home:
            raise I18nError("the site's language menu does not list %s" % code)
        # A custom build may keep that language alone (KB_UI_LANGUAGES).
        r = subprocess.run([sys.executable, "-B", str(tools / "build_web.py"), "--i18n", str(data),
                            "--out", str(tmp / "web1"), "--langs", code, "--warn-size"])
        if r.returncode:
            raise I18nError("build_web.py failed with only %s built in" % code)
        page = (tmp / "web1" / "index.html").read_text(encoding="utf-8")
        if 'LANG_DEFAULT="%s"' % code not in page:
            raise I18nError("a page with only %s built in does not default to it" % code)
        others = [c for c in codes(load_registry(data)) if c != code and '"%s":{"label"' % c in page]
        if others:
            raise I18nError("a page with only %s built in still offers %s" % (code, ", ".join(others)))
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)
    if before is not None and git_status() != before:
        raise I18nError("building with a new language changed files in the repository")


# ---------------------------------------------------------------- main

def main(argv=None):
    ap = argparse.ArgumentParser(description="Languages and translated text (i18n/).")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check", help="check the registry, the tables and the code")
    sub.add_parser("stats", help="gzipped cost of each language in the web page")
    p = sub.add_parser("pseudo", help="copy i18n/ with an added pseudo language")
    p.add_argument("--out", required=True)
    p.add_argument("--code", default="en-XA")
    s = sub.add_parser("selftest", help="prove a language is added by data alone")
    s.add_argument("--code", default="en-XA")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "check":
            reg = check()
            print("i18n: %d languages, all consistent" % len(reg["languages"]))
        elif args.cmd == "stats":
            whole, rows = stats()
            print("i18n: string tables %d bytes gzipped" % whole)
            for code, n in rows:
                print("  %-10s %6d bytes" % (code, n))
        elif args.cmd == "pseudo":
            print("i18n: wrote %s" % pseudo(args.out, args.code))
        elif args.cmd == "selftest":
            selftest(args.code)
            print("i18n: a new language (%s) reached the web page and the site with no code change"
                  % args.code)
    except I18nError as e:
        print("i18n: error: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
