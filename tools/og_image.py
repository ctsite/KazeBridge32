#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Render the site's link preview images with headless Chrome.

site/assets/og-<language>.png carries the language's headline (its "h1" in
i18n/site.json) under the logo; site/assets/og.png carries none and serves
any language without an image of its own. tools/build_site.py picks the
image per language. Run it after changing a headline or tools/og_image.html,
then run tools/build_site.py, since the pages name each image by a hash of
its content.

    python3 tools/og_image.py [--chrome PATH] [--only CODE ...]
"""

import argparse
import html
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TEMPLATE = ROOT / "tools" / "og_image.html"
ASSETS = ROOT / "site" / "assets"
CHROMES = [
    "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
    "/Applications/Chromium.app/Contents/MacOS/Chromium",
    "google-chrome", "google-chrome-stable", "chromium", "chromium-browser",
]


def find_chrome(given):
    for c in [given] if given else CHROMES:
        path = c if os.path.isabs(c) else shutil.which(c)
        if path and os.path.exists(path):
            return path
    sys.exit("og_image: Chrome not found; give its path with --chrome")


def render(chrome, page, out):
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "og.html"
        src.write_text(page, encoding="utf-8")
        shot = Path(tmp) / "og.png"
        subprocess.run([chrome, "--headless", "--hide-scrollbars", "--force-device-scale-factor=1",
                        "--window-size=1200,630", "--default-background-color=00000000",
                        "--user-data-dir=" + str(Path(tmp) / "profile"),
                        "--screenshot=" + str(shot), src.as_uri()],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
        shutil.copyfile(shot, out)
    print("og_image: wrote %s" % out.relative_to(ROOT))


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--chrome", help="path to Chrome or Chromium")
    p.add_argument("--only", nargs="*", help="language codes to render; og.png is rendered when none is given")
    a = p.parse_args(argv)
    chrome = find_chrome(a.chrome)
    registry = json.loads((ROOT / "i18n" / "languages.json").read_text(encoding="utf-8"))
    site = json.loads((ROOT / "i18n" / "site.json").read_text(encoding="utf-8"))
    template = TEMPLATE.read_text(encoding="utf-8")
    icon = (ASSETS / "icon.svg").as_uri()
    default = next(x for x in registry["languages"] if x["code"] == registry["default"])

    def page(lang, text):
        fields = {"lang": lang["html"], "font": lang["font"], "icon": icon,
                  "class": "with-text" if text else "", "text": html.escape(text)}
        out = template
        for k, v in fields.items():
            out = out.replace("{{%s}}" % k, v)
        return out

    if not a.only:
        render(chrome, page(default, ""), ASSETS / "og.png")
    for lang in registry["languages"]:
        if a.only and lang["code"] not in a.only:
            continue
        # "\n" marks where the site breaks a headline; the image balances its own lines.
        text = ("" if lang["cjk"] else " ").join(site.get(lang["code"], {}).get("h1", "").split("\n"))
        if text:
            render(chrome, page(lang, text), ASSETS / ("og-%s.png" % lang["code"]))


if __name__ == "__main__":
    main()
