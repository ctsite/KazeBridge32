#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Draw web/src/touch-icon.png, the settings page's icon on a phone's home
screen, from site/assets/icon.svg with headless Chrome.

Phones round the corners themselves, so the mark's ground fills the square
here. The picture is part of the settings page (tools/build_web.py), so it
is written with a small palette. Run it after changing icon.svg:

    python3 tools/touch_icon.py [--chrome PATH]
"""

import argparse
import re
import struct
import subprocess
import tempfile
import zlib
from collections import Counter
from pathlib import Path

import og_image

ROOT = Path(__file__).resolve().parent.parent
SVG = ROOT / "site" / "assets" / "icon.svg"
OUT = ROOT / "web" / "src" / "touch-icon.png"
SIZE = 180
COLOURS = 96


def square(svg):
    """The mark with its rounded ground widened to the whole square."""
    svg, n = re.subn(r'<rect x="2" y="2" width="96" height="96" rx="22"', '<rect width="100" height="100"', svg)
    if n != 1:
        raise SystemExit("touch_icon: icon.svg's ground isn't the rectangle this script knows")
    return re.sub(r'width="100" height="100">', 'width="%d" height="%d">' % (SIZE, SIZE), svg, count=1)


def render(chrome, svg):
    with tempfile.TemporaryDirectory() as tmp:
        page, shot = Path(tmp) / "icon.html", Path(tmp) / "icon.png"
        page.write_text("<style>*{margin:0}svg{display:block}</style>" + svg, encoding="utf-8")
        subprocess.run([chrome, "--headless", "--hide-scrollbars", "--force-device-scale-factor=1",
                        "--window-size=%d,%d" % (SIZE, SIZE), "--user-data-dir=" + str(Path(tmp) / "profile"),
                        "--screenshot=" + str(shot), page.as_uri()],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
        return shot.read_bytes()


def chunks(png):
    at = 8
    while at < len(png):
        n = struct.unpack(">I", png[at:at + 4])[0]
        yield png[at + 4:at + 8], png[at + 8:at + 8 + n]
        at += 12 + n


def pixels(png):
    """The rows of an 8-bit RGB or RGBA image, as lists of (r, g, b)."""
    parts = list(chunks(png))
    w, h, depth, kind = struct.unpack(">IIBB", parts[0][1][:10])
    if (w, h, depth) != (SIZE, SIZE, 8) or kind not in (2, 6):
        raise SystemExit("touch_icon: Chrome drew something else than %d x %d in 8-bit colour" % (SIZE, SIZE))
    bpp = 3 if kind == 2 else 4
    raw = zlib.decompress(b"".join(d for t, d in parts if t == b"IDAT"))
    rows, prev, stride = [], bytearray(w * bpp), w * bpp
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b, c = prev[i], prev[i - bpp] if i >= bpp else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append([tuple(line[x:x + 3]) for x in range(0, stride, bpp)])
        prev = line
    return rows


def palette_png(rows):
    seen = Counter(p for row in rows for p in row)
    colours = [c for c, _ in seen.most_common(COLOURS)]
    near = {p: min(range(len(colours)), key=lambda i: sum((a - b) ** 2 for a, b in zip(p, colours[i]))) for p in seen}
    data = b"".join(b"\0" + bytes(near[p] for p in row) for row in rows)

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 3, 0, 0, 0))
            + chunk(b"PLTE", b"".join(bytes(c) for c in colours)) + chunk(b"IDAT", zlib.compress(data, 9)) + chunk(b"IEND", b""))


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--chrome", help="path to Chrome or Chromium")
    chrome = og_image.find_chrome(p.parse_args().chrome)
    png = palette_png(pixels(render(chrome, square(SVG.read_text(encoding="utf-8")))))
    OUT.write_bytes(png)
    print("touch_icon: wrote %s, %d bytes" % (OUT.relative_to(ROOT), len(png)))


if __name__ == "__main__":
    main()
