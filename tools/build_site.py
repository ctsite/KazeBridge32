#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the project website from i18n/site.json (standard library only).

  python3 tools/build_site.py
      Regenerate the committed pages in site/: index.html and install/index.html
      for every language in i18n/languages.json, the default language at the
      top and each other one in its own folder (site.dir).
  python3 tools/build_site.py --check
      Fail if the committed pages are out of date (CI runs this).
  python3 tools/build_site.py --out _site [--esp-web-tools]
      Build a deployable copy: site/'s static files plus the pages. With
      --esp-web-tools, also download the installer's libraries, the pinned
      ESP Web Tools and esptool-js releases, from the npm registry, check each
      against its pinned sha512, and unpack ESP Web Tools' web bundle into
      _site/assets/esp-web-tools/ and esptool-js's bundle into
      _site/assets/esptool-js/, each with its licence. _site/assets/ewt-dialog.js
      then gives ESP Web Tools' install dialog a name that stays the same
      across its releases.
  python3 tools/build_site.py --i18n DIR --out _site
      Use another copy of the language data (tools/i18n.py selftest does).

The install pages offer the release found in <out>/firmware/manifest.json and
manifest-4mb.json, which tools/make_manifest.py writes. Without them they say
that no release is out yet; that is the state of the committed pages.

The landing pages embed a demo: the bridge's own page, built by
tools/build_web.py, with site/assets/demo.js answering its API in the
browser. Like the release parts, it is only in a deployable copy (--out),
at demo/app.html, and never committed.

All copy lives in i18n/site.json, one object per language code with the same
keys (tools/i18n.py checks them); the languages themselves, their names and
folders come from i18n/languages.json. In copy, `code`, **bold** and [text](url) are the only markup, and
{name} fills in a value. A \\n in a headline marks where it breaks. Shared
styles and scripts in site/assets/ are edited directly.
"""

import argparse
import base64
import hashlib
import html
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
from pathlib import Path

# The shared language module; no bytecode cache in the source tree.
sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import i18n  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
SITE = ROOT / "site"


def stamp(name):
    """An asset's name with a hash of its content as the query, so a deploy
    never pairs new pages with an older copy that a browser or Cloudflare
    kept (assets are cached for hours)."""
    data = (SITE / "assets" / name).read_bytes()
    return "%s?v=%s" % (name, hashlib.sha256(data).hexdigest()[:10])

REPO = "https://github.com/ctsite/KazeBridge32"
REPO_NAME = REPO.split("github.com/", 1)[1]
BRANCH = "main"
BASE = "https://kazebridge32.ctsite.cc/"

# The website's Google Analytics stream (assets/analytics.js), used after a
# visitor allows it and on BASE's host only. Measurement IDs are public, since
# every page shows them; this one has nothing to do with the bridges' reports
# (docs/usage-statistics.md). "" builds a site without analytics, for a fork.
GA_ID = "G-ZV7Y46J80M"

# ESP Web Tools, pinned by version and by the npm tarball's integrity hash.
# To bump: npm view esp-web-tools@<version> dist.integrity
EWT_VERSION = "10.5.2"
EWT_INTEGRITY = "sha512-i5qsHv1bnrb/9gmKEN7qIaDTMOMy6OctrgFVXStrU2s79erY2Z7IKydveNk0eDhQTarfwyR4eXspOUIF6kYawg=="
EWT_URL = "https://registry.npmjs.org/esp-web-tools/-/esp-web-tools-%s.tgz"
EWT_DIR = "assets/esp-web-tools"
# The install dialog's chunk has a hashed name that changes with each ESP Web
# Tools release; this module, written next to the bundle, imports it under a
# stable one for assets/install.js.
EWT_DIALOG = "assets/ewt-dialog.js"

# esptool-js, pinned the same way. assets/install.js reads the board's chip and
# flash size with it before ESP Web Tools opens, to pick the build that fits.
# To bump: npm view esptool-js@<version> dist.integrity
ESPTOOL_JS_VERSION = "0.7.1"
ESPTOOL_JS_INTEGRITY = "sha512-vw1isT5ROHgpRmMG3y6B81dceeZ7O1WhF1x05qFbAlH8N0N/pOQqODzJLA+36lCbOXCw06iA4CWctyrQQ7VeSA=="
ESPTOOL_JS_URL = "https://registry.npmjs.org/esptool-js/-/esptool-js-%s.tgz"
ESPTOOL_JS_DIR = "assets/esptool-js"

# esp_image_flash_size_t: the high nibble of byte 3 of an image header.
IMAGE_FLASH_MB = {n: 1 << n for n in range(8)}

# Same wait as the official manifests (tools/make_manifest.py).
IMPROV_WAIT_S = 30

# The film and the wordless loops cut from it, in assets/film/: a language's
# film in two shapes, <code>-16x9 and <code>-4x5, each an .mp4 with its .jpg
# poster. A language without one shows the default language's.
FILM_DIR = "film"
FILM_DATE = "2026-12-27T12:00:00+08:00"
FILM_LENGTH = "PT35S"

# The demo page, built into deployable copies only.
DEMO_PAGE = "demo/app.html"

# Static files that never go into a deployed copy.
NOT_DEPLOYED = ("README.md", ".gitignore", ".DS_Store")


class Error(Exception):
    pass


# ---------------------------------------------------------------- copy

def esc(s):
    return html.escape(str(s), quote=True)


PLACEHOLDER = re.compile(r"\{(\w+)\}")


# Terms that stay on one line: Wi-Fi, and model numbers. Browsers break at
# their hyphens, and other hyphens would spoil copying and searching.
TERM = re.compile(r"\b(?:Wi-Fi|(?=[A-Z0-9-]*\d)[A-Z0-9]+(?:-[A-Z0-9]+)+)\b")


def unbroken(page):
    """The page with those terms kept whole, in its text and nowhere else."""
    head, body = page.split("<body", 1)
    parts = re.split(r"(<(?:script|style|code|option)\b.*?</(?:script|style|code|option)>|<[^>]*>)", body, flags=re.S)
    return head + "<body" + "".join(x if x.startswith("<") else TERM.sub(r'<span class="nb">\g<0></span>', x) for x in parts)


def rich(s, **values):
    """Escape copy, fill in {values}, then apply the copy's markup."""
    def fill(m):
        if m.group(1) not in values:
            raise Error("copy needs a value for {%s}: %s" % (m.group(1), s))
        return esc(values[m.group(1)])
    out = PLACEHOLDER.sub(fill, esc(s))
    out = re.sub(r"`([^`]+)`", r"<code>\1</code>", out)
    out = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", out)
    out = re.sub(r"\[([^\]]+)\]\(([^)\s]+)\)", r'<a href="\2">\1</a>', out)
    return out.replace("\n", "<br>")


# ---------------------------------------------------------------- art

GLOBE = ('<svg viewBox="0 0 20 20" width="16" height="16" aria-hidden="true" fill="none" stroke="currentColor" '
         'stroke-width="1.5"><circle cx="10" cy="10" r="7.5"/><path d="M2.5 10h15M10 2.5c2.2 2.3 3.2 4.8 3.2 '
         '7.5s-1 5.2-3.2 7.5c-2.2-2.3-3.2-4.8-3.2-7.5s1-5.2 3.2-7.5z"/></svg>')

ICON_APP = ('<svg viewBox="0 0 24 24" aria-hidden="true" fill="none" stroke="currentColor" stroke-width="1.6" '
            'stroke-linecap="round" stroke-linejoin="round"><rect x="6" y="2.5" width="12" height="19" rx="2.5"/>'
            '<path d="M9.5 12 12 9.8l2.5 2.2M10.3 11.3v3.2h3.4v-3.2"/></svg>')
ICON_BOARD = ('<svg viewBox="0 0 24 24" aria-hidden="true" fill="none" stroke="currentColor" stroke-width="1.6" '
              'stroke-linecap="round" stroke-linejoin="round"><rect x="5" y="3" width="14" height="18" rx="2"/>'
              '<rect x="8.5" y="9" width="7" height="7" rx="1"/><path d="M8 5.5h8M2.5 8h2.5M2.5 12h2.5M2.5 16h2.5'
              'M19 8h2.5M19 12h2.5M19 16h2.5"/></svg>')
ICON_UNIT = ('<svg viewBox="0 0 24 24" aria-hidden="true" fill="none" stroke="currentColor" stroke-width="1.6" '
             'stroke-linecap="round" stroke-linejoin="round"><rect x="2.5" y="5" width="19" height="8" rx="2.5"/>'
             '<path d="M6 10.5h12M8 16.5l-1 3M12 16.5v3M16 16.5l1 3"/></svg>')

# The header's repository link, after the one in Tasmota's documentation:
# GitHub's mark, the repository's name, and below it the release (built in)
# with the stars and forks (site.js, from GitHub's API).
GH_MARK = ('<svg class="gh-mark" viewBox="0 0 24 24" width="26" height="26" aria-hidden="true" fill="currentColor">'
           '<path d="M10.226 17.284c-2.965-.36-5.054-2.493-5.054-5.256 0-1.123.404-2.336 1.078-3.144-.292-.741-.247'
           '-2.314.09-2.965.898-.112 2.111.36 2.83 1.01.853-.269 1.752-.404 2.853-.404 1.1 0 1.999.135 2.807.382.696'
           '-.629 1.932-1.1 2.83-.988.315.606.36 2.179.067 2.942.72.854 1.101 2 1.101 3.167 0 2.763-2.089 4.852-5.098 '
           '5.234.763.494 1.28 1.572 1.28 2.807v2.336c0 .674.561 1.056 1.235.786 4.066-1.55 7.255-5.615 7.255-10.646'
           'C23.5 6.188 18.334 1 11.978 1 5.62 1 .5 6.188.5 12.545c0 4.986 3.167 9.12 7.435 10.669.606.225 1.19-.18 '
           '1.19-.786V20.63a2.9 2.9 0 0 1-1.078.224c-1.483 0-2.359-.808-2.987-2.313-.247-.607-.517-.966-1.034-1.033'
           '-.27-.023-.359-.135-.359-.27 0-.27.45-.471.898-.471.652 0 1.213.404 1.797 1.235.45.651.921.943 1.483.943'
           '.561 0 .92-.202 1.437-.719.382-.381.674-.718.944-.943"/></svg>')
_FACT = ('<svg viewBox="0 0 16 16" width="12" height="12" aria-hidden="true" fill="none" stroke="currentColor" '
         'stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round">%s</svg>')
GH_TAG = _FACT % '<path d="M1.75 2.75v4.5l7 7 5.5-5.5-7-7h-4.5a1 1 0 0 0-1 1z"/><circle cx="5" cy="5" r=".9"/>'
GH_STAR = _FACT % '<path d="M8 1.75l1.93 3.9 4.32.63-3.13 3.05.74 4.3L8 11.6l-3.86 2.03.74-4.3L1.75 6.28l4.32-.63z"/>'
GH_FORK = _FACT % ('<circle cx="4.25" cy="3.25" r="1.5"/><circle cx="11.75" cy="3.25" r="1.5"/>'
                   '<circle cx="8" cy="12.75" r="1.5"/><path d="M4.25 4.75v.75c0 1.4 1 2.25 2.5 2.25h2.5c1.5 0 '
                   '2.5-.85 2.5-2.25v-.75M8 7.75v3.5"/>')


def repo_link(t, version):
    facts = ['<span class="gh-fact">%s%s</span>' % (GH_TAG, esc(version))] if version else []
    facts += ['<span class="gh-fact" data-gh-%s hidden>%s<span></span></span>' % (k, icon)
              for k, icon in (("stars", GH_STAR), ("forks", GH_FORK))]
    label = esc(t["gh_label"].replace("{repo}", REPO_NAME))
    return ('<a class="gh" href="%s" aria-label="%s" title="%s" data-gh="%s">%s'
            '<span class="gh-text"><span class="gh-name">%s</span><span class="gh-facts">%s</span></span></a>'
            % (REPO, label, label, REPO_NAME, GH_MARK, esc(REPO_NAME), "".join(facts)))


CHECK = ('<svg viewBox="0 0 20 20" width="18" height="18" aria-hidden="true" fill="none" stroke="currentColor" '
         'stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M4.5 10.5l3.5 3.5 7.5-8"/></svg>')
CROSS = ('<svg viewBox="0 0 20 20" width="18" height="18" aria-hidden="true" fill="none" stroke="currentColor" '
         'stroke-width="2" stroke-linecap="round"><path d="M6 6l8 8M14 6l-8 8"/></svg>')


PLAY = '<svg viewBox="0 0 20 20" width="20" height="20" aria-hidden="true" fill="currentColor"><path d="M6 3.6v12.8L16.5 10z"/></svg>'
PAUSE = ('<svg viewBox="0 0 20 20" width="18" height="18" aria-hidden="true" fill="currentColor">'
         '<rect x="5" y="4" width="3.6" height="12" rx="1"/><rect x="11.4" y="4" width="3.6" height="12" rx="1"/></svg>')
CHEVRON = ('<svg class="chev" viewBox="0 0 20 20" width="18" height="18" aria-hidden="true" fill="none" stroke="currentColor" '
           'stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M5 7.5l5 5 5-5"/></svg>')


def film_files(reg, code):
    """The film in this language, or in the default one: {shape: (video,
    poster)} with each asset's stamped name, and whose it is as "code"; or
    None when the site has none."""
    for c in (code, reg["default"]):
        names = {shape: ["%s/%s-%s.%s" % (FILM_DIR, c, shape, ext) for ext in ("mp4", "jpg")] for shape in ("16x9", "4x5")}
        if all((SITE / "assets" / n).is_file() for pair in names.values() for n in pair):
            return dict({shape: [stamp(n) for n in pair] for shape, pair in names.items()}, code=c)
    return None


def film_ld(t, reg, film):
    """The film for search engines."""
    if not film:
        return ""
    video, poster = film["16x9"]
    data = {"@context": "https://schema.org", "@type": "VideoObject", "name": t["film_title"], "description": t["film_desc"],
            "thumbnailUrl": BASE + "assets/" + poster, "contentUrl": BASE + "assets/" + video,
            "uploadDate": FILM_DATE, "duration": FILM_LENGTH,
            "inLanguage": next(x["html"] for x in reg["languages"] if x["code"] == film["code"])}
    return '<script type="application/ld+json">%s</script>\n' % json.dumps(data, ensure_ascii=False).replace("</", "<\\/")


def film_section(t, a, film):
    """The film. Its opening drawing lies on the band as part of the page;
    a click puts the player in its place (site.js), and without scripts the
    link opens the video itself."""
    if not film:
        return ""
    (wide, wide_jpg), (tall, tall_jpg) = film["16x9"], film["4x5"]
    return """
<section class="band warm film" id="film" aria-labelledby="h-film">
  <div class="wrap">
    <h2 id="h-film">{h2}</h2>
    <div class="film-stage">
      <a class="film-play" href="{a}{wide}" data-wide="{a}{wide}" data-tall="{a}{tall}" data-title="{title}">
        <picture><source media="(max-width: 640px)" srcset="{a}{tall_jpg}" width="864" height="1080"><img src="{a}{wide_jpg}" width="1600" height="900" alt="" decoding="async"></picture>
        <span class="btn">{icon}<span>{play}<small>{length}</small></span></span>
      </a>
    </div>
    <div class="film-foot">
      <p>{note}</p>
      <details><summary>{words_h}</summary><ol>{words}</ol></details>
    </div>
  </div>
</section>
""".format(a=a, h2=esc(t["film_h2"]), wide=wide, tall=tall, wide_jpg=wide_jpg, tall_jpg=tall_jpg, title=esc(t["film_title"]),
           icon=PLAY, play=esc(t["film_play"]), length=esc(t["film_len"]), note=rich(t["film_note"]),
           words_h=esc(t["film_words_h"]), words="".join("<li>%s</li>" % esc(w) for w in t["film_words"]))


def loop(t, a, name, alt):
    """A silent, wordless clip of the film that plays while it is in view,
    unless the visitor asked for less motion or paused it (site.js)."""
    video, poster = "%s/%s.mp4" % (FILM_DIR, name), "%s/%s.jpg" % (FILM_DIR, name)
    if not all((SITE / "assets" / n).is_file() for n in (video, poster)):
        return ""
    return ('<div class="loop"><video src="%s%s" poster="%s%s" width="960" height="576" muted loop playsinline preload="none" '
            'role="img" aria-label="%s"></video><button type="button" data-pause="%s" data-play="%s" aria-label="%s" hidden>%s%s</button></div>'
            % (a, stamp(video), a, stamp(poster), esc(alt), esc(t["loop_pause"]), esc(t["loop_play"]), esc(t["loop_play"]), PAUSE, PLAY))


def versus(t):
    """An infrared hub beside the bridge: each question on its own line, the
    two answers under it, so the table needs no other layout on a phone."""
    rows = "".join('<tbody><tr><th colspan="2" scope="rowgroup">%s</th></tr><tr><td class="no">%s%s</td><td class="yes">%s%s</td></tr></tbody>'
                   % (esc(ask), CROSS, esc(no), CHECK, esc(yes)) for ask, no, yes in t["state_rows"])
    return ('<table class="versus"><caption>%s</caption><thead><tr>%s</tr></thead>%s</table>'
            % (esc(t["state_cap"]), "".join('<th scope="col">%s</th>' % esc(c) for c in t["state_cols"]), rows))


def unit_art(alt):
    """The hero: an indoor unit blowing cool air, above its tile in a home app."""
    return ('<svg class="unit" viewBox="0 0 480 200" role="img" aria-label="%s">'
            '<rect class="unit-body" x="40" y="14" width="400" height="96" rx="28"/>'
            '<rect class="unit-vent" x="84" y="82" width="312" height="11" rx="5.5"/>'
            '<circle class="unit-led" cx="398" cy="42" r="5"/>'
            '<g class="air"><path d="M120 134q120 40 240 0"/><path d="M152 168q88 30 176 0"/>'
            '<path d="M186 196q54 18 108 0"/></g></svg>' % esc(alt))


# ---------------------------------------------------------------- pages

def rel(depth):
    return "../" * depth


def page_href(up, lang_dir, page):
    return (up + lang_dir + page) or "./"


def redirect_script(reg, up, page):
    """Default-language pages only: send first-time visitors to their
    language, by the registry's rules, the same as the bridge's UI. An
    explicit choice (site.js) wins."""
    rules = [[prefix, reg["by_code"][code]["site"]["dir"]] for prefix, code in i18n.detect_table(reg)]
    return """<script>
try {
  if (!localStorage.getItem('lang')) {
    var t = ((navigator.languages && navigator.languages[0]) || navigator.language || '').toLowerCase();
    var m = %s, to = '';
    for (var i = 0; i < m.length; i++) if (t.indexOf(m[i][0]) === 0) { to = m[i][1]; break; }
    if (to) location.replace('%s' + to + '%s' + location.search + location.hash);
  }
} catch (e) { /* storage blocked: stay on this page */ }
</script>
""" % (json.dumps(rules, ensure_ascii=False, separators=(",", ":")).replace("</", "<\\/"), up, page)


def html_class(lang):
    """Classes for language-dependent site styles, from the registry."""
    names = [n for n, on in (("cjk", lang["cjk"]), ("phrase", lang["site"]["phrase_breaks"])) if on]
    return ' class="%s"' % " ".join(names) if names else ""


# The site's name for search engines, on the landing pages.
SITE_LD = ('<script type="application/ld+json">%s</script>\n'
           % json.dumps({"@context": "https://schema.org", "@type": "WebSite", "name": "KazeBridge32", "url": BASE}))


def analytics_script(lang, a, page):
    """The question about analytics, on every page; it asks and loads
    nothing on another host."""
    if not GA_ID:
        return ""
    return ('<script src="%s%s" data-id="%s" data-host="%s" data-lang="%s" data-page="%s" defer></script>\n'
            % (a, stamp("analytics.js"), GA_ID, BASE.split("/")[2], lang["html"], page.strip("/") or "home"))


def consent_bar(t, privacy):
    """The question itself, in a template: analytics.js puts it on the page,
    so crawlers and link previews that run no scripts never see it, and
    data-nosnippet keeps it out of the search results of those that do."""
    if not GA_ID:
        return ""
    return """<template id="consent-bar"><section class="consent" aria-label="%s" data-nosnippet>
  <p>%s<a href="%s#website">%s</a></p>
  <div><button type="button" class="btn quiet" data-consent="denied">%s</button><button type="button" class="btn quiet" data-consent="granted">%s</button></div>
</section></template>
""" % (esc(t["ga_label"]), esc(t["ga_text"]), privacy, esc(t["foot_privacy"]), esc(t["ga_decline"]), esc(t["ga_allow"]))


def consent_button(t, hidden=" hidden"):
    return '<button type="button" class="link-btn" data-consent-reset%s>%s</button>' % (hidden, esc(t["foot_analytics"]))


def frame(reg, t, lang, page, body, title, desc, extra_head="", version=None):
    code, hl, native = lang["code"], lang["html"], lang["name"]
    ldir, og = lang["site"]["dir"], lang["site"]["og_locale"]
    langs = reg["languages"]
    depth = (ldir + page).count("/")
    up = rel(depth)
    a = up + "assets/"
    home = page_href(up, ldir, "")
    install = page_href(up, ldir, "install/")
    privacy = page_href(up, ldir, "privacy/")

    alts = "\n".join('<link rel="alternate" hreflang="%s" href="%s%s%s">'
                     % (x["site"]["hreflang"], BASE, x["site"]["dir"], page) for x in langs)
    menu = "".join('<li><a href="%s" hreflang="%s" lang="%s"%s>%s</a></li>'
                   % (page_href(up, x["site"]["dir"], page), x["site"]["hreflang"], x["html"],
                      ' aria-current="page"' if x["code"] == code else "", esc(x["name"]))
                   for x in langs)
    # Link previews: the language's own image with its headline, or the shared
    # one without words; tools/og_image.py renders both.
    og_img = "og-%s.png" % code
    if (SITE / "assets" / og_img).exists():
        og_alt = t["og_alt_text"].replace("{text}", ("" if lang["cjk"] else " ").join(t["h1"].split("\n")))
    else:
        og_img, og_alt = "og.png", t["og_alt"]
    og_alts = "\n".join('<meta property="og:locale:alternate" content="%s">' % x["site"]["og_locale"]
                        for x in langs if x["code"] != code)
    cur = ' aria-current="page"'
    return unbroken("""<!doctype html>
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Generated by tools/build_site.py from i18n/site.json. Do not edit. -->
<html lang="{hl}"{cjk}>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{title}</title>
<meta name="description" content="{desc}">
<link rel="canonical" href="{base}{ldir}{page}">
{alts}
<link rel="alternate" hreflang="x-default" href="{base}{page}">
<meta property="og:site_name" content="KazeBridge32">
<meta property="og:type" content="website">
<meta property="og:title" content="{title}">
<meta property="og:description" content="{desc}">
<meta property="og:url" content="{base}{ldir}{page}">
<meta property="og:locale" content="{og}">
{og_alts}
<meta property="og:image" content="{base}assets/{v_og}">
<meta property="og:image:type" content="image/png">
<meta property="og:image:width" content="1200">
<meta property="og:image:height" content="630">
<meta property="og:image:alt" content="{og_alt}">
<meta name="twitter:card" content="summary_large_image">
<meta name="twitter:image:alt" content="{og_alt}">
<meta name="theme-color" content="#f4f7f8" media="(prefers-color-scheme: light)">
<meta name="theme-color" content="#0f1619" media="(prefers-color-scheme: dark)">
<link rel="icon" href="{a}{v_icon}" type="image/svg+xml">
<link rel="stylesheet" href="{a}{v_css}">
{site_ld}{redirect}{analytics}{extra_head}</head>
<body>
<a class="skip" href="#main">{skip}</a>
{consent}<header class="wrap masthead">
  <a class="wordmark" href="{home}"><img src="{a}{v_icon}" alt="" width="28" height="28">KazeBridge32</a>
  <a class="nav" href="{install}"{cur_install}>{nav_install}</a>
  <a class="nav hide-s" href="{repo}/tree/{branch}/docs">{nav_docs}</a>
  <a class="tip" href="{boba}" aria-label="{support_boba}" title="{support_boba}">
    <img src="{a}{v_boba}" width="24" height="24" alt=""><span>{support_boba}</span>
  </a>
  <details class="lang">
    <summary aria-label="{lang_menu}">{globe}<span>{native}</span></summary>
    <ul>{menu}</ul>
  </details>
  {repo_link}
</header>

<main id="main">
{body}
  <section class="wrap support" id="support" aria-labelledby="h-support">
    <div class="intro">
      <h2 id="h-support">{support_h2}</h2>
      <p>{support_p}</p>
    </div>
    <div>
      <div class="actions">
        <a class="btn" href="{boba}"><img src="{a}{v_boba}" width="24" height="24" alt="">{support_boba}</a>
        <a href="https://paypal.me/tasict">{support_paypal}</a>
      </div>
      <p class="fine">{support_note}</p>
    </div>
  </section>
</main>

<footer>
  <div class="wrap">
    <div class="foot">
      <div>
        <p>{foot_made}</p>
        <ul>
          <li><a href="{repo}">{nav_source}</a></li>
          <li><a href="{repo}/releases">{foot_releases}</a></li>
          <li><a href="{repo}/blob/{branch}/docs/roadmap.md">{foot_roadmap}</a></li>
          <li><a href="{repo}/issues">{foot_issues}</a></li>
          <li><a href="{repo}/blob/{branch}/LICENSE">{foot_license}</a></li>
          <li><a href="{privacy}"{cur_privacy}>{foot_privacy}</a></li>
{foot_analytics}        </ul>
      </div>
      <ul class="langs">{menu}</ul>
    </div>
    <p class="tm">{tm}</p>
  </div>
</footer>
<script src="{a}{v_js}"></script>
</body>
</html>
""".format(
        hl=hl, cjk=html_class(lang), title=esc(title), desc=esc(desc), base=BASE, ldir=ldir, page=page, alts=alts, og=og, a=a,
        og_alts=og_alts, v_og=stamp(og_img), og_alt=esc(og_alt),
        v_icon=stamp("icon.svg"), v_css=stamp("site.css"), v_boba=stamp("boba.png"), v_js=stamp("site.js"),
        site_ld=SITE_LD if not page else "", redirect=redirect_script(reg, up, page) if code == reg["default"] else "",
        extra_head=extra_head, analytics=analytics_script(lang, a, page), consent=consent_bar(t, privacy),
        privacy=privacy, cur_privacy=cur if page == "privacy/" else "", foot_privacy=esc(t["foot_privacy"]),
        foot_analytics="          <li>%s</li>\n" % consent_button(t) if GA_ID else "",
        skip=esc(t["skip"]), home=home, install=install, cur_install=cur if page == "install/" else "",
        nav_install=esc(t["nav_install"]), nav_docs=esc(t["nav_docs"]), nav_source=esc(t["nav_source"]),
        repo=REPO, branch=BRANCH, repo_link=repo_link(t, version), lang_menu=esc(t["lang_menu"]), globe=GLOBE, native=esc(native), menu=menu,
        boba="https://tasict.bobaboba.me", support_boba=esc(t["support_boba"]),
        support_h2=esc(t["support_h2"]), support_p=esc(t["support_p"]),
        support_paypal=esc(t["support_paypal"]), support_note=esc(t["support_note"]),
        body=body.strip("\n"), foot_made=esc(t["foot_made"]), foot_releases=esc(t["foot_releases"]),
        foot_roadmap=esc(t["foot_roadmap"]), foot_issues=esc(t["foot_issues"]),
        foot_license=esc(t["foot_license"]), tm=esc(t["tm"])))


def shop_line(copy, cls="shop"):
    """A line naming example listings in a shop, for the languages whose text
    has one. Its links are marked sponsored for search engines."""
    if not copy:
        return ""
    links = rich(copy).replace('<a href=', '<a rel="sponsored nofollow noopener" href=')
    return '\n      <p class="%s">%s</p>' % (cls, links)


def chip(label, kind):
    return '<span class="chip chip-%s">%s</span>' % (kind, esc(label))


# How each brand's apps reach the bridge, row by row as in site.json's
# "apps": on your network, an account plus the network, a cloud account,
# some models, not supported. A brand may end with true, after its rows:
# it works with the current beta only, marked with the UI's word for that
# channel ("beta") and explained under its rows ("beta_note"); the row of
# icons above leaves its apps out until then.
APP_KINDS = (
    ("yes", "yes", "cloud", "cloud", "partial", "yes"),
    ("account", "cloud", "yes", "no"),
    ("cloud", "cloud", "cloud", "no"),
    ("cloud",),
    ("cloud", "yes"),
    ("account",),
    ("cloud", "cloud", "yes", "cloud", "cloud"),
    ("yes", "yes", "no"),
    ("account",),
)

# The App Store icons of each row's apps, in the same shape: files in
# assets/apps/, named in site.json's "app_alt". Rows the bridge doesn't
# support show none. The icons above the brands show each once, in this order.
APP_ICONS = (
    (("daikin-mobile-controller",), ("onecta",), ("onecta",), ("skyporthome",), ("daikin-comfort-control",), ("daikin-airbase", "daikin-skyfi")),
    (("panasonic-smart-app",), ("panasonic-comfort-cloud",), ("eolia",), ()),
    (("aircloud-home",), ("aircloud-go",), ("shirokuma-kun",), ()),
    (("hotai-smart-home",),),
    (("airmon-iliving",), ("smart-m-air",)),
    (("mydyson",),),
    (("mitsubishi-electric-tw",), ("melcloud-home",), ("melcloud",), ("mitsubishi-comfort",), ("kumo-cloud-canada",)),
    (("airzone-cloud",), ("airzone-cloud",), ()),
    (("xiaomi-home",),),
)
ICON_PX = 144


def app_icon(t, a, slug, size, alt=None):
    return ('<img src="%sapps/%s.png" width="%d" height="%d" alt="%s" decoding="async">'
            % (a, slug, size, size, esc(t["app_alt"][slug] if alt is None else alt)))


def beta_chip(t, flag):
    return " " + chip(t["beta"], "beta") if flag == [True] else ""


def row_chips(t, status, kind, flag):
    """An app row's status, with the beta mark kept beside it on a phone."""
    both = chip(status, kind) + beta_chip(t, flag)
    return '<span class="chips">%s</span>' % both if flag == [True] else both


def app_strip(t, a):
    """The apps to pick from, each a link to its row under its brand, which
    site.js opens. Apps that work with the beta only (their brand's flag, or
    the row's own) aren't among them."""
    seen, items = set(), []
    for brand, rows in zip(t["apps"], APP_ICONS):
        if brand[2:] == [True]:
            continue
        for row, slugs in zip(brand[1], rows):
            if row[5:] == [True]:
                continue
            for slug in slugs:
                if slug not in seen:
                    seen.add(slug)
                    # Named as on a phone, without what the name goes on to
                    # say in brackets; the title has all of it.
                    name = t["app_alt"][slug]
                    items.append('<li><a href="#app-%s" title="%s">%s<span>%s</span></a></li>'
                                 % (slug, esc(name), app_icon(t, a, slug, 60, ""), esc(re.split(r"\s*[(\uff08]", name)[0])))
    return '<ul class="app-icons">%s</ul>' % "".join(items)


def makers_html(t, a, first_about):
    """The brands, closed until one is picked: its apps and how the bridge
    reaches each, then what else there is to know. site.json's "brands"
    follow the brands of "apps" after the first, whose adapters have a list
    of their own (first_about); any left over have no app of theirs."""
    if len(t["apps"]) != len(APP_KINDS) or len(APP_ICONS) != len(APP_KINDS):
        raise SystemExit("site.json: apps has %d brands, APP_KINDS %d, APP_ICONS %d"
                         % (len(t["apps"]), len(APP_KINDS), len(APP_ICONS)))
    out, anchored = [], set()

    def maker(name, flag, apps, body):
        sub = "<small>%s</small>" % esc(apps) if apps else ""
        out.append('<details class="maker"><summary><h4>%s%s</h4>%s%s</summary>%s</details>'
                   % (esc(name), beta_chip(t, flag), sub, CHEVRON, body))

    about = [first_about] + ['<p class="maker-about">%s</p>' % rich(b[1]) for b in t["brands"]]
    for entry, kinds, icons, text in zip(t["apps"], APP_KINDS, APP_ICONS, about):
        brand, rows = entry[:2]
        if len(rows) != len(kinds) or len(rows) != len(icons):
            raise SystemExit("site.json: apps of %s has %d rows, APP_KINDS %d, APP_ICONS %d"
                             % (brand, len(rows), len(kinds), len(icons)))
        items = []
        for (name, where, status, how, url, *flag), kind, slugs in zip(rows, kinds, icons):
            link = ('<a class="store" href="%s" rel="noopener">%s</a>' % (esc(url), esc(t["apps_store"]))) if url else ""
            # The icons above link to the first row that shows each: the
            # row itself, or for its second icon an empty marker, both
            # outside the icon column, which screen readers skip.
            ids = [s for s in slugs if s not in anchored]
            anchored.update(ids)
            first = ' id="app-%s"' % ids[0] if ids and ids[0] == slugs[0] else ""
            more = "".join('<span class="app-at" id="app-%s"></span>' % s for s in ids if s != slugs[0])
            marks = "".join('<span class="app-ico">%s</span>' % app_icon(t, a, s, 40) for s in slugs)
            items.append('<li%s>%s<div class="app-icos" aria-hidden="true">%s</div><div><p class="app-name"><strong>%s</strong> %s</p>%s<p>%s</p>%s</div></li>'
                         % (first, more, marks, esc(name), row_chips(t, status, kind, flag),
                            '<p class="app-where">%s</p>' % esc(where) if where else "", rich(how), link))
        beta = entry[2:] == [True] or any(row[5:] == [True] for row in rows)
        note = '<p class="beta-note">%s</p>' % rich(t["beta_note"]) if beta else ""
        maker(brand, entry[2:], t["list_sep"].join(row[0] for row in rows), '<ul class="apps">%s</ul>%s%s' % ("".join(items), note, text))
    for brand, text in zip(t["brands"][len(t["apps"]) - 1:], about[len(t["apps"]):]):
        maker(brand[0], brand[2:], "", text)
    return "".join(out)


# The author's other projects, in the order of site.json's "family": each
# has its mark in assets/family/, and site.js counts a click by this name.
FAMILY = ("namibridge32", "zigrouter")


def family_section(t, a):
    """The other projects at the end of the landing page, each with its mark,
    what it is for, the box it needs and one link to its own site."""
    cards = "".join(
        '<li><div class="family-name"><img src="%s%s" width="44" height="44" alt="" decoding="async">'
        '<h3>%s</h3></div><p class="family-for">%s</p><p>%s</p><p class="family-go"><a href="%s">%s</a>%s</p></li>'
        % (a, stamp("family/%s.svg" % slug), esc(name), esc(hook), rich(text), esc(url), esc(go),
           " <small>%s</small>" % esc(note) if note else "")
        for slug, (name, hook, text, url, go, note) in zip(FAMILY, t["family"]))
    return """
<section class="band" id="family" aria-labelledby="h-family">
  <div class="wrap">
    <div class="intro">
      <h2 id="h-family">%s</h2>
      <p>%s</p>
    </div>
    <ul class="family">%s</ul>
  </div>
</section>
""" % (esc(t["family_h2"]), rich(t["family_p"]), cards)


def family_line(t):
    """The same two projects as one sentence, for the end of the install page."""
    return rich(t["family_line"], **{slug: item[3] for slug, item in zip(FAMILY, t["family"])})


def home_page(t, lang, film):
    ldir = lang["site"]["dir"]
    up = rel(ldir.count("/"))
    install = page_href(up, ldir, "install/")
    assets = up + "assets/"

    flow_icons = (ICON_APP, ICON_BOARD, ICON_UNIT)
    flow = []
    for i, (name, sub) in enumerate(t["flow"]):
        flow.append('<li class="node"><span class="node-icon">%s</span><strong>%s</strong><small>%s</small></li>'
                    % (flow_icons[i], esc(name), esc(sub)))
        if i < len(t["flow_links"]):
            flow.append('<li class="link" aria-hidden="true"><span>%s</span></li>' % esc(t["flow_links"][i]))

    def pairs(items):
        return "".join("<li><h3>%s</h3><p>%s</p></li>" % (esc(h), rich(p)) for h, p in items)

    # The status column marks only what isn't supported; the site doesn't
    # say what has run on real hardware.
    daikin = "".join('<div><dt>%s%s</dt><dd>%s</dd></div>' % (esc(n), " " + chip(s, "no") if s else "", rich(p))
                     for n, s, p in t["daikin"])
    daikin = ('<div class="maker-about"><h5>%s</h5><p>%s</p><dl class="devs">%s</dl></div>'
              % (esc(t["daikin_h3"]), rich(t["daikin_p"]), daikin))
    plats = "".join(
        '<li class="plat"><h3>%s</h3><p class="plat-sub">%s</p><ul>%s</ul></li>'
        % (esc(p[0]), esc(p[1]), "".join("<li>%s%s</li>" % (CHECK, rich(b)) for b in p[2:]))
        for p in t["plats"])
    # Why it exists: modifying the device (crosses) against the bridge (checks).
    why = "".join(
        '<li class="plat %s"><h3>%s</h3><p class="plat-sub">%s</p><ul>%s</ul></li>'
        % (cls, esc(c[0]), esc(c[1]), "".join("<li>%s%s</li>" % (mark, rich(b)) for b in c[2:]))
        for c, cls, mark in zip(t["why"], ("why-no", "why-yes"), (CROSS, CHECK)))
    # What a reader needs first, then the notes on each brand's protocol.
    def doc_links(items):
        return "".join('<li><a href="%s/blob/%s/%s">%s</a><small>%s</small></li>'
                       % (REPO, BRANCH, path, esc(label), esc(sub)) for label, path, sub in items)
    docs = doc_links(d for d in t["docs"] if "protocol" not in d[1])
    docs_more = doc_links(d for d in t["docs"] if "protocol" in d[1])
    docs_lang = '<p class="fine">%s</p>' % esc(t["docs_lang"]) if t["docs_lang"] else ""

    # The demo's tips name the page's own tabs and the first unit.
    ui = dict(zip(("status", "mqtt", "settings", "logs", "fw", "info", "acct"), t["demo_ui"]), room=t["demo_names"][0])
    demo_tips = "".join('<li><strong>%s</strong><span>%s</span></li>' % (esc(h), rich(p, **ui))
                        for h, p in t["demo_tips"])

    return """
<div class="wrap">
  <section class="hero" aria-labelledby="hero-title">
    <div class="hero-copy">
      <h1 id="hero-title">{h1}</h1>
      <p class="lede">{lede}</p>
      <div class="actions">
        <a class="btn" href="#devices">{cta_devices}</a>
        <a class="btn quiet" href="{install}">{cta_install}</a>
      </div>
      <p class="hero-demo"><a href="#demo">{cta_demo}</a></p>
    </div>
    <div class="room">
      {unit}
      <div class="tile" aria-hidden="true">
        <span class="tile-icon">{icon_unit}</span>
        <div class="tile-name"><strong>{tile_room}</strong><span>{tile_status}</span></div>
        <span class="tile-now">{tile_now}</span>
      </div>
      <p class="hint">{tile_via}</p>
    </div>
  </section>
</div>
{film}
<section class="band" id="devices" aria-labelledby="h-dev">
  <div class="wrap">
    <h2 id="h-dev">{dev_h2}</h2>
    <div class="finder" id="apps">
      <div>
        <h3>{apps_h3}</h3>
        <p>{apps_p}</p>
      </div>
      {strip}
    </div>
    <h3 class="makers-h">{makers_h3}</h3>
    <div class="makers">{makers}</div>
    <p class="dev-note">{dev_p}</p>{dev_shop}
  </div>
</section>

<section class="band" id="why" aria-labelledby="h-why">
  <div class="wrap">
    <div class="beside">
      <div class="intro">
        <h2 id="h-why">{why_h2}</h2>
        <p>{why_p}</p>
      </div>
      {keep}
    </div>
    <ul class="plats">{why}</ul>
  </div>
</section>

<section class="band" id="state" aria-labelledby="h-state">
  <div class="wrap">
    <div class="beside">
      <div class="intro">
        <h2 id="h-state">{state_h2}</h2>
        <p>{state_p}</p>
      </div>
      {state}
    </div>
    {versus}
    <p class="fine">{state_note}</p>
  </div>
</section>

<section class="band" id="start" aria-labelledby="h-start">
  <div class="wrap">
    <div class="beside">
      <div class="intro">
        <h2 id="h-start">{steps_h2}</h2>
        <p>{steps_p}</p>
        <p class="actions"><a class="btn" href="{install}">{steps_cta}</a></p>{steps_shop}
      </div>
      {plug}
    </div>
    <ol class="steps">{steps}</ol>
  </div>
</section>

<section class="band cool demo" id="demo" aria-labelledby="h-demo">
  <div class="wrap">
    <div class="demo-grid">
      <div class="demo-side">
        <div class="intro">
          <h2 id="h-demo">{demo_h2}</h2>
          <p>{demo_p}</p>
        </div>
        <ol class="demo-tips">{demo_tips}</ol>
        <p class="fine">{demo_note}</p>
        <p><button type="button" class="link-btn" data-demo-reset>{demo_reset}</button></p>
      </div>
      <div class="phone">
        <iframe src="{demo_src}" title="{demo_frame}" loading="lazy"></iframe>
      </div>
    </div>
  </div>
</section>

<section class="band" aria-labelledby="h-plat">
  <div class="wrap">
    <div class="intro">
      <h2 id="h-plat">{plat_h2}</h2>
      <p>{plat_p}</p>
    </div>
    <ul class="plats">{plats}</ul>
    <p class="cert" id="certification">{cert}</p>
  </div>
</section>

<section class="band" aria-labelledby="h-local">
  <div class="wrap">
    <div class="intro">
      <h2 id="h-local">{local_h2}</h2>
      <p>{local_p}</p>
    </div>
    <ol class="flow">
      {flow}
    </ol>
    <ul class="privacy">{privacy}</ul>
  </div>
</section>

<section class="band" aria-labelledby="h-feat">
  <div class="wrap">
    <div class="intro">
      <h2 id="h-feat">{feat_h2}</h2>
      <p>{feat_p}</p>
    </div>
    <ul class="feats">{feats}</ul>
  </div>
</section>

<section class="band" id="docs" aria-labelledby="h-docs">
  <div class="wrap">
    <div class="intro">
      <h2 id="h-docs">{docs_h2}</h2>
      <p>{docs_p}</p>
    </div>
    <ul class="docs">{docs}</ul>
    <details class="docs-more"><summary>{docs_more_h}</summary><ul class="docs">{docs_more}</ul></details>
    {docs_lang}
  </div>
</section>
{family}""".format(
        h1=rich(t["h1"]), lede=rich(t["lede"]), install=install, cta_install=esc(t["cta_install"]),
        cta_devices=esc(t["cta_devices"]), unit=unit_art(t["unit_alt"]), icon_unit=ICON_UNIT,
        tile_room=esc(t["tile_room"]), tile_status=esc(t["tile_status"]), tile_now=esc(t["tile_now"]),
        tile_via=esc(t["tile_via"]), why_h2=esc(t["why_h2"]), why_p=rich(t["why_p"]), why=why,
        local_h2=esc(t["local_h2"]), local_p=rich(t["local_p"]),
        flow="\n      ".join(flow), privacy=pairs(t["privacy"]), feat_h2=esc(t["feat_h2"]),
        feat_p=rich(t["feat_p"]), feats=pairs(t["feats"]), dev_h2=esc(t["dev_h2"]), dev_p=rich(t["dev_p"]),
        dev_shop=shop_line(t["dev_shop"], "dev-note shop"), steps_shop=shop_line(t["steps_shop"], "fine shop"),
        apps_h3=esc(t["apps_h3"]), apps_p=rich(t["apps_p"]), strip=app_strip(t, assets), makers_h3=esc(t["makers_h3"]),
        makers=makers_html(t, assets, daikin), film=film_section(t, assets, film), cert=rich(t["cert"]),
        keep=loop(t, assets, "keep", t["keep_alt"]), state=loop(t, assets, "state", t["state_alt"]),
        state_h2=esc(t["state_h2"]), state_p=rich(t["state_p"]), state_note=rich(t["state_note"]), versus=versus(t), plug=loop(t, assets, "plug", t["plug_alt"]),
        steps_h2=esc(t["steps_h2"]), steps_p=rich(t["steps_p"]), steps=pairs(t["steps"]),
        steps_cta=esc(t["steps_cta"]), plat_h2=esc(t["plat_h2"]), plat_p=rich(t["plat_p"]), plats=plats,
        docs_h2=esc(t["docs_h2"]), docs_p=rich(t["docs_p"]), docs=docs, docs_lang=docs_lang,
        docs_more_h=esc(t["docs_more"]), docs_more=docs_more, family=family_section(t, assets),
        cta_demo=esc(t["cta_demo"]), demo_h2=esc(t["demo_h2"]), demo_p=rich(t["demo_p"]), demo_tips=demo_tips,
        demo_note=rich(t["demo_note"]), demo_reset=esc(t["demo_reset"]), demo_frame=esc(t["demo_frame"]),
        demo_src=esc("%s%s?l=%s" % (up, DEMO_PAGE, lang["code"])))


def esptool_builds(t, release, up):
    """One <details> per build: the factory image and its esptool command
    for a new install, then the separate parts for an update."""
    rows = []
    sets = [(release["main"], t["build_main"])]
    if release.get("four"):
        sets.append((release["four"], t["build_4mb"]))

    def files(parts):
        return '<ul class="files">%s</ul>' % "".join(
            '<li><a href="%sfirmware/%s" download><code>%s</code></a> <small>0x%x</small></li>'
            % (up, esc(p["path"]), esc(p["path"].rsplit("/", 1)[-1]), p["offset"]) for p in parts)

    def command(chip, parts):
        cmd = " \\\n  ".join(["python -m esptool --chip %s write_flash" % chip] +
                             ["0x%x %s" % (p["offset"], p["path"].rsplit("/", 1)[-1]) for p in parts])
        return "<pre><code>%s</code></pre>" % esc(cmd)

    for manifest, label in sets:
        for b in manifest["builds"]:
            family = b["chipFamily"]
            chip = family.lower().replace("-", "")
            body = ""
            if b.get("factory"):
                one = [{"path": b["factory"], "offset": 0}]
                body += "<p>%s</p>%s%s<p>%s</p>" % (rich(t["esptool_factory"]), files(one), command(chip, one),
                                                     rich(t["esptool_parts"]))
            body += files(b["parts"]) + command(chip, b["parts"])
            rows.append('<details class="build"><summary>%s</summary>%s</details>' % (rich(label, chip=family), body))
    return "\n    ".join(rows)


# The install page's words for reading the board (assets/install.js).
DETECT_KEYS = ("det_reading", "det_found", "det_moved", "det_small", "det_no_build", "det_unknown",
               "det_failed", "det_wait", "det_retry", "det_manual", "det_no_port", "det_own_chip",
               "det_own_small", "det_no_psram", "det_psram_unknown", "det_reduced_4mb", "det_cancelled")


def builds_of(manifest):
    """Each build's chip family and flash size in MB, for assets/install.js."""
    return {"builds": [{"chip": b["chipFamily"], "flash": b["flash"]} for b in manifest["builds"]]}


def install_page(t, lang, release):
    ldir = lang["site"]["dir"]
    up = rel((ldir + "install/").count("/"))
    a = up + "assets/"
    readme = "%s#building" % REPO
    strings = {k: t[k] for k in ("own_ok", "own_not_merged", "own_app", "own_unknown", "own_version")
               + DETECT_KEYS}
    # What assets/install.js needs to read the board before ESP Web Tools
    # opens: the libraries, and per official option the flash size of each
    # chip's build, so it can move to the option whose build fits.
    data = {"t": strings, "wait": IMPROV_WAIT_S,
            "lib": {"esptool": up + ESPTOOL_JS_DIR + "/bundle.js", "dialog": up + EWT_DIALOG}, "options": {}}

    if release:
        v = release["version"]
        status = ('<p class="release">%s <span class="sep" aria-hidden="true">·</span> '
                  '<a href="%s/releases/tag/%s">%s</a> <span class="sep" aria-hidden="true">·</span> '
                  '<a href="%s/tree/%s">%s</a></p>'
                  % (rich(t["rel_latest"], version=v), REPO, esc(v), esc(t["rel_notes"]), REPO, esc(v),
                     rich(t["rel_source"], version=v)))
        options = [('main', up + "firmware/manifest.json", rich(t["opt_main_h"], version=v), rich(t["opt_main_p"]))]
        data["options"]["main"] = builds_of(release["main"])
        if release.get("four"):
            options.append(('4mb', up + "firmware/manifest-4mb.json", rich(t["opt_4mb_h"]), rich(t["opt_4mb_p"])))
            data["options"]["4mb"] = builds_of(release["four"])
        esptool = '<p>%s</p>\n    %s\n    <p>%s</p>\n    <pre><code>python -m esptool erase_flash</code></pre>' % (
            rich(t["esptool_p"]), esptool_builds(t, release, up), rich(t["esptool_erase"]))
    else:
        status = '<div class="notice"><h2>%s</h2><p>%s</p></div>' % (
            esc(t["rel_none_h"]), rich(t["rel_none_p"], readme=readme))
        options = []
        esptool = '<p>%s</p>\n    <p class="fine">%s</p>' % (rich(t["esptool_p"]), rich(t["esptool_none"]))
    options.append(('own', "", rich(t["opt_own_h"]), rich(t["opt_own_p"])))

    opts = "".join(
        '<label class="option"><input type="radio" name="fw" value="%s"%s%s>'
        '<span><strong>%s</strong><small>%s</small></span></label>'
        % (value, ' data-manifest="%s"' % esc(m) if m else "", " checked" if i == 0 else "", h, p)
        for i, (value, m, h, p) in enumerate(options))
    first = options[0][1]
    after = "".join("<li>%s</li>" % rich(s) for s in t["after"])
    if t["dialog_lang"]:
        after += "<li>%s</li>" % rich(t["dialog_lang"])
    def requirements(rows):
        return "".join("<div><dt>%s</dt><dd>%s</dd></div>" % (esc(h), rich(p)) for h, p in rows)
    custom = "%s/blob/%s/docs/guide/custom-builds.md" % (REPO, BRANCH)
    own = "".join("<p>%s</p>" % rich(s, readme=readme, custom=custom) for s in t["own"])

    # One clear step: the checklist, then Connect, which picks the build by
    # itself, within the first screen. The board guide, the choice of build,
    # USB help and the other ways to install open on request; install.js
    # opens the USB help by itself when no port was chosen.
    hw = "".join('<div><dt>%s</dt><dd>%s</dd></div>' % (esc(b), rich(w)) for b, w in t["hw_rows"])
    # How to search for a board, then, for languages whose text names
    # shops, example listings and their disclaimer.
    search = '\n      <p>%s</p>' % rich(t["hw_search"])
    shop = shop_line(t["hw_shop"])
    if shop:
        shop += ('\n      <p class="fine">%s</p>' % rich(t["hw_shop_note"]) if t["hw_shop_note"] else "")
    body = """
<div class="wrap install">
  <section class="install-head" aria-labelledby="h-install">
    <h1 id="h-install">{h1}</h1>
    <p class="lede">{lede}</p>
    {notice}
  </section>

  <section class="prepare" aria-labelledby="h-req">
    <h2 id="h-req">{req_h2}</h2>
    <dl class="checklist">{reqs}</dl>
    <details class="guide" id="boards">
      <summary>{hw_btn}</summary>
      <p>{hw_lede}</p>
      <dl class="reqs">{hw}</dl>{search}
      <p class="fine">{hw_why}</p>{shop}
    </details>
  </section>

  <div id="flash" class="installer" data-installer data-t='{data}'>
    <div class="go">
      <esp-web-install-button{manifest}>
        <button slot="activate" class="btn" type="button">{connect}</button>
        <p slot="unsupported" class="warn">{unsupported}</p>
        <p slot="not-allowed" class="warn">{not_allowed}</p>
      </esp-web-install-button>
      <p class="own-status" data-board aria-live="polite"></p>
      <p class="actions confirm" data-confirm hidden><button class="btn" type="button" data-anyway>{det_anyway}</button><button class="text-btn" type="button" data-cancel>{det_cancel}</button></p>
      <p class="warn ewt-missing">{ewt_missing}</p>
      <noscript><p class="warn">{noscript}</p></noscript>
      {keep_p}
    </div>
    <details class="choose"{choose_open}>
      <summary>{opt_more}</summary>
      <fieldset class="options">
        <legend class="sr-only">{legend}</legend>
        {opts}
      </fieldset>
      <div class="own" data-own hidden>
        <label class="file"><span>{own_label}</span><input type="file" accept=".bin,application/octet-stream"></label>
        <p class="own-status" data-own-status aria-live="polite"></p>
        <p class="warn">{own_warn}</p>
      </div>
    </details>
  </div>
  <div class="after-card">
    <details class="help" data-usb-help><summary>{usb_help}</summary><dl class="reqs">{help_rows}</dl></details>
    {status}
  </div>

  <section class="band-s" aria-labelledby="h-after">
    <h2 id="h-after">{after_h2}</h2>
    <ul class="ticks">{after}</ul>
  </section>

  <section class="band-s" aria-labelledby="h-adv">
    <h2 id="h-adv">{adv_h2}</h2>
    <details class="build" id="esptool">
      <summary><h3>{esptool_h2}</h3></summary>
      {esptool}
    </details>
    <details class="build" id="own">
      <summary><h3>{own_h2}</h3></summary>
      {own}
    </details>
  </section>

  <p class="fine credit">{credit}</p>
  <p class="family-line">{family}</p>
</div>
""".format(
        h1=esc(t["inst_h1"]), lede=rich(t["inst_lede"]),
        status=status if release else "", notice="" if release else status,
        data=esc(json.dumps(data, ensure_ascii=False, separators=(",", ":"))), legend=esc(t["opt_legend"]),
        opts=opts, own_label=esc(t["own_label"]), own_warn=rich(t["own_warn"]),
        manifest=' manifest="%s"' % esc(first) if first else "", connect=esc(t["connect"]),
        unsupported=rich(t["unsupported"]), not_allowed=rich(t["not_allowed"]),
        ewt_missing=rich(t["ewt_missing"]), noscript=rich(t["noscript"]),
        det_anyway=esc(t["det_anyway"]), det_cancel=esc(t["det_cancel"]),
        keep_p='<p class="fine" data-not-own>%s</p>' % rich(t["keep_p"]) if release else "",
        opt_more=esc(t["opt_more"]), choose_open="" if release else " open",
        after_h2=esc(t["after_h2"]), after=after, adv_h2=esc(t["adv_h2"]),
        req_h2=esc(t["req_h2"]), reqs=requirements(t["reqs"][:3]),
        hw_btn=esc(t["hw_btn"]), hw_lede=rich(t["hw_lede"]), hw=hw, hw_why=rich(t["hw_why"]), search=search, shop=shop,
        usb_help=esc(t["usb_help"]), help_rows=requirements(t["reqs"][3:]), esptool_h2=esc(t["esptool_h2"]), esptool=esptool,
        own_h2=esc(t["own_h2"]), own=own, family=family_line(t),
        credit=rich(t["ewt_credit"], version=EWT_VERSION, license=a + "esp-web-tools/LICENSE",
                    esptool=ESPTOOL_JS_VERSION, esptool_license=up + ESPTOOL_JS_DIR + "/LICENSE"))
    head = ('<script type="module" src="%sesp-web-tools/install-button.js"></script>\n'
            '<script src="%s%s" defer></script>\n' % (a, a, stamp("install.js")))
    return body, head


def privacy_page(t):
    """What the bridge and this site send. The settings page links to
    #statistics, the question about analytics to #website."""
    links = {"issues": REPO + "/issues", "google": "https://www.google.com/policies/privacy/partners/"}

    def ps(items):
        # The button isn't copy: a mark holds its place through the markup.
        return "".join("<p>%s</p>" % rich(s, choice="\0", **links).replace("\0", consent_button(t, "")) for s in items)

    def ul(items):
        return "<ul>%s</ul>" % "".join("<li>%s</li>" % rich(s) for s in items)
    return """
<div class="wrap doc">
  <h1>{h1}</h1>
  <p class="fine">{date}</p>
  <p class="lede">{lead}</p>
  <h2 id="bridge">{bridge_h}</h2>
  {bridge}
  <section id="statistics" aria-labelledby="h-statistics">
    <h3 id="h-statistics">{stats_h}</h3>
    {stats}
    {stats_list}
    {stats_more}
  </section>
  <h2 id="website">{site_h}</h2>
  {site}
  {site_list}
  {ga}
  {site_more}
  <h2 id="questions">{end_h}</h2>
  {end}
</div>
""".format(
        h1=esc(t["pv_h1"]), date=esc(t["pv_date"]), lead=rich(t["pv_lead"]), bridge_h=esc(t["pv_bridge_h"]), bridge=ps(t["pv_bridge"]),
        stats_h=esc(t["pv_stats_h"]), stats=ps(t["pv_stats"]), stats_list=ul(t["pv_stats_list"]), stats_more=ps(t["pv_stats_more"]),
        site_h=esc(t["pv_site_h"]), site=ps([t["pv_site"]]), site_list=ul(t["pv_site_list"]),
        ga=ps(t["pv_site_ga"]) if GA_ID else "", site_more=ps(t["pv_site_more"]), end_h=esc(t["pv_end_h"]), end=ps([t["pv_end"]]))


def render(reg, text, release):
    """Return {relative path: html} for every page."""
    out = {}
    for lang in reg["languages"]:
        t, ldir = text[lang["code"]], lang["site"]["dir"]
        v = release["version"] if release else None
        film = film_files(reg, lang["code"])
        out[ldir + "index.html"] = frame(reg, t, lang, "", home_page(t, lang, film),
                                         t["home_title"], t["home_desc"], film_ld(t, reg, film), version=v)
        body, head = install_page(t, lang, release)
        out[ldir + "install/index.html"] = frame(reg, t, lang, "install/", body,
                                                 t["inst_title"], t["inst_desc"], head, version=v)
        out[ldir + "privacy/index.html"] = frame(reg, t, lang, "privacy/", privacy_page(t),
                                                 t["pv_title"], t["pv_desc"], version=v)
    if not GA_ID:
        # Without analytics nothing of it may be left behind.
        for name, page in out.items():
            left = re.search(r"analytics\.js|gtag|googletagmanager|consent", page)
            if left:
                raise Error("%s: %s without a GA_ID" % (name, left.group(0)))
    urls = ["  <url><loc>%s</loc></url>" % esc(BASE + path[:-len("index.html")]) for path in out]
    out["sitemap.xml"] = ('<?xml version="1.0" encoding="UTF-8"?>\n'
                          '<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">\n'
                          + "\n".join(urls) + "\n</urlset>\n")
    # Crawlers may read everything but the demo, which says noindex itself.
    out["robots.txt"] = "User-agent: *\nAllow: /\n\nSitemap: %ssitemap.xml\n" % BASE
    return out


# ---------------------------------------------------------------- release

def image_flash_mb(path):
    """The flash size in MB that an ESP image's header declares."""
    with open(path, "rb") as f:
        head = f.read(4)
    if len(head) < 4 or head[0] != 0xE9:
        raise Error("%s: not an ESP image (no 0xE9 magic)" % path)
    if head[3] >> 4 not in IMAGE_FLASH_MB:
        raise Error("%s: unknown flash size %d in the image header" % (path, head[3] >> 4))
    return IMAGE_FLASH_MB[head[3] >> 4]


def load_release(out):
    """The release the install pages offer, from the manifests in <out>/firmware/."""
    main = out / "firmware" / "manifest.json"
    if not main.is_file():
        return None
    release = {"main": json.loads(main.read_text("utf-8"))}
    four = out / "firmware" / "manifest-4mb.json"
    if four.is_file():
        release["four"] = json.loads(four.read_text("utf-8"))
    release["version"] = release["main"]["version"]
    for m in release.values():
        if isinstance(m, dict):
            for b in m["builds"]:
                for p in b["parts"]:
                    if not (out / "firmware" / p["path"]).is_file():
                        raise Error("%s: part missing: firmware/%s" % (out, p["path"]))
                # The bootloader, the first part, declares the flash size the
                # build needs; the installer compares it with the board's.
                boot = min(b["parts"], key=lambda p: p["offset"])
                b["flash"] = image_flash_mb(out / "firmware" / boot["path"])
                # The factory image sits next to the app, which is the last
                # part (tools/make_manifest.py); releases before it had none.
                app = b["parts"][-1]["path"]
                factory = app[:-len(".bin")] + "-factory.bin"
                if (out / "firmware" / factory).is_file():
                    b["factory"] = factory
    return release


# ---------------------------------------------------------------- demo

def build_demo(out, reg, text, i18n_dir, version):
    """Write <out>/demo/app.html: the bridge's page from tools/build_web.py,
    with assets/demo.js loaded ahead of it to answer its API in the browser,
    and the demo's words for every language."""
    langs = {code: {"names": t["demo_names"], "modes": t["demo_modes"], "ssid": t["demo_ssid"]}
             for code, t in text.items()}
    cfg = {"fallback": reg["default"], "version": version, "built": time.strftime("%Y-%m-%d %H:%M:%S"),
           "langs": langs}
    with tempfile.TemporaryDirectory() as tmp:
        r = subprocess.run([sys.executable, "-B", str(ROOT / "tools" / "build_web.py"), "--i18n", str(i18n_dir),
                            "--out", tmp, "--warn-size"], capture_output=True, text=True)
        if r.returncode:
            raise Error("build_web.py failed:\n%s%s" % (r.stdout, r.stderr))
        page = (Path(tmp) / "index.html").read_text("utf-8")
    if page.count("</head>") != 1:
        raise Error("build_web.py: the page has no single </head>")
    head = ('<meta name="robots" content="noindex"><script>window.KB_DEMO=%s;</script>'
            '<script src="../assets/%s"></script></head>'
            % (json.dumps(cfg, ensure_ascii=False, separators=(",", ":")).replace("</", "<\\/"), stamp("demo.js")))
    dest = out / DEMO_PAGE
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_text(page.replace("</head>", head), "utf-8")
    print("wrote the demo, %s, firmware %s" % (dest, version))


# ---------------------------------------------------------------- ESP Web Tools

def download_pinned(name, version, url, integrity, tgz=None):
    """A pinned npm tarball, from the registry or a file, checked against its
    pinned integrity."""
    if tgz:
        data = Path(tgz).read_bytes()
    else:
        url = url % version
        print("downloading", url)
        req = urllib.request.Request(url, headers={"User-Agent": "build_site.py"})
        with urllib.request.urlopen(req, timeout=60) as r:
            data = r.read()
    algo, want = integrity.split("-", 1)
    got = base64.b64encode(hashlib.new(algo, data).digest()).decode()
    if got != want:
        raise Error("%s %s: %s does not match the pinned integrity" % (name, version, algo))
    return data


def unpack(data, dest, member):
    """Unpack into a fresh dest the files that member(tar name) maps to a
    path; return how many."""
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir(parents=True)
    count = 0
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as tar:
        for m in tar.getmembers():
            rel_name = member(m.name)
            if not m.isfile() or not rel_name or rel_name.startswith("/") or ".." in rel_name.split("/"):
                continue
            target = dest / rel_name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(tar.extractfile(m).read())
            count += 1
    return count


def fetch_esp_web_tools(dest, dialog, tgz=None):
    """Unpack the pinned ESP Web Tools web bundle and licence into dest, and
    write dialog: a module that loads its install dialog under a stable name."""
    data = download_pinned("esp-web-tools", EWT_VERSION, EWT_URL, EWT_INTEGRITY, tgz)

    def member(name):
        if name == "package/LICENSE":
            return "LICENSE"
        if name.startswith("package/dist/web/"):
            return name[len("package/dist/web/"):]
        return None
    count = unpack(data, dest, member)
    if not (dest / "install-button.js").is_file() or not (dest / "LICENSE").is_file():
        raise Error("esp-web-tools %s: no dist/web/install-button.js or LICENSE in the package" % EWT_VERSION)
    (dest / "README.txt").write_text(
        "ESP Web Tools %s (https://github.com/esphome/esp-web-tools), unmodified:\n"
        "dist/web/ and LICENSE from the npm package esp-web-tools@%s.\n"
        "Licensed under the Apache License 2.0; see LICENSE.\n" % (EWT_VERSION, EWT_VERSION), "utf-8")
    print("unpacked esp-web-tools %s (%d files) into %s" % (EWT_VERSION, count, dest))

    # assets/install.js opens the dialog itself once it has read the board,
    # as the bundle's own connect() does, so it needs the chunk that defines it.
    marker = 'customElements.define("ewt-install-dialog"'
    chunks = [f for f in sorted(dest.glob("install-dialog-*.js")) if marker in f.read_text("utf-8")]
    if len(chunks) != 1:
        raise Error("esp-web-tools %s: expected one install-dialog-*.js that defines ewt-install-dialog, found %d"
                    % (EWT_VERSION, len(chunks)))
    # Where install.js reads how an installation ended.
    if "_installState" not in chunks[0].read_text("utf-8"):
        raise Error("esp-web-tools %s: the install dialog has no _installState" % EWT_VERSION)
    path = os.path.relpath(chunks[0], dialog.parent).replace(os.sep, "/")
    dialog.write_text("// Written by tools/build_site.py: ESP Web Tools %s's install dialog,\n"
                      "// whose chunk name changes with each release, under a stable name.\n"
                      'export * from "./%s";\n' % (EWT_VERSION, path), "utf-8")
    print("wrote %s -> %s" % (dialog, path))


def fetch_esptool_js(dest, tgz=None):
    """Unpack the pinned esptool-js browser bundle and licence into dest."""
    data = download_pinned("esptool-js", ESPTOOL_JS_VERSION, ESPTOOL_JS_URL, ESPTOOL_JS_INTEGRITY, tgz)
    names = {"package/bundle.js": "bundle.js", "package/LICENSE": "LICENSE"}
    unpack(data, dest, names.get)
    if not (dest / "bundle.js").is_file() or not (dest / "LICENSE").is_file():
        raise Error("esptool-js %s: no bundle.js or LICENSE in the package" % ESPTOOL_JS_VERSION)
    exports = re.findall(r"export\s*\{([^}]*)\}", (dest / "bundle.js").read_text("utf-8"))
    names = {n.split(" as ")[-1].strip() for e in exports for n in e.split(",")}
    if not {"ESPLoader", "Transport"} <= names:
        raise Error("esptool-js %s: bundle.js does not export ESPLoader and Transport" % ESPTOOL_JS_VERSION)
    (dest / "README.txt").write_text(
        "esptool-js %s (https://github.com/espressif/esptool-js), unmodified:\n"
        "bundle.js and LICENSE from the npm package esptool-js@%s.\n"
        "Licensed under the Apache License 2.0; see LICENSE.\n" % (ESPTOOL_JS_VERSION, ESPTOOL_JS_VERSION), "utf-8")
    print("unpacked esptool-js %s into %s" % (ESPTOOL_JS_VERSION, dest))


# ---------------------------------------------------------------- main

def copy_static(out):
    def ignore(d, names):
        skip = [n for n in names if n in NOT_DEPLOYED]
        if Path(d) == SITE:
            skip += [n for n in names if n == "firmware"]
        if Path(d) == SITE / "assets":
            generated = {Path(EWT_DIR).name, Path(ESPTOOL_JS_DIR).name, Path(EWT_DIALOG).name}
            skip += [n for n in names if n in generated]
        return skip
    shutil.copytree(SITE, out, ignore=ignore, dirs_exist_ok=True)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--out", type=Path, help="build a deployable copy here instead of updating site/")
    p.add_argument("--check", action="store_true", help="fail if the pages in site/ are out of date")
    p.add_argument("--esp-web-tools", action="store_true",
                   help="add the installer's pinned libraries, ESP Web Tools and esptool-js (with --out)")
    p.add_argument("--esp-web-tools-tgz", metavar="FILE",
                   help="use this downloaded esp-web-tools tarball instead of fetching it")
    p.add_argument("--esptool-js-tgz", metavar="FILE",
                   help="use this downloaded esptool-js tarball instead of fetching it")
    p.add_argument("--demo-version", metavar="VERSION",
                   help="the version the demo's pretend bridge runs (with --out; default: the release's), "
                        "an older one so that the demo offers the release as an update")
    p.add_argument("--i18n", type=Path, default=i18n.I18N_DIR,
                   help="language data directory (default: i18n; with --out unless it is i18n)")
    opts = p.parse_args(argv)
    if opts.check and opts.out:
        p.error("--check works on site/ only")
    if opts.i18n.resolve() != i18n.I18N_DIR and not opts.out:
        p.error("--i18n needs --out: site/ is built from i18n/ only")
    if opts.esp_web_tools and not opts.out:
        p.error("--esp-web-tools needs --out: the bundle is never committed")

    try:
        reg = i18n.load_registry(opts.i18n)
        text = i18n.load_site(reg, opts.i18n)
        out = opts.out.resolve() if opts.out else SITE
        if out != SITE and SITE in out.parents:
            raise Error("--out must be outside site/")
        if out == SITE:
            release = None  # the committed pages never carry a release
        else:
            out.mkdir(parents=True, exist_ok=True)
            copy_static(out)
            release = load_release(out)
        pages = render(reg, text, release)

        if opts.check:
            stale = [n for n, h in pages.items()
                     if not (SITE / n).is_file() or (SITE / n).read_text("utf-8") != h]
            if stale:
                print("out of date: %s\nrun python3 tools/build_site.py" % ", ".join("site/" + n for n in stale),
                      file=sys.stderr)
                return 1
            print("site/ is up to date")
            return 0

        for name, page in pages.items():
            path = out / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(page, "utf-8")
            print("wrote", path.relative_to(ROOT) if ROOT in path.parents else path)
        if release:
            print("install pages offer release %s" % release["version"])
        if out != SITE:
            version = opts.demo_version or (release["version"] if release else (ROOT / "version.txt").read_text("utf-8").strip())
            build_demo(out, reg, text, opts.i18n, version)
        if opts.esp_web_tools:
            fetch_esp_web_tools(out / EWT_DIR, out / EWT_DIALOG, opts.esp_web_tools_tgz)
            fetch_esptool_js(out / ESPTOOL_JS_DIR, opts.esptool_js_tgz)
    except (Error, i18n.I18nError, OSError, ValueError) as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
