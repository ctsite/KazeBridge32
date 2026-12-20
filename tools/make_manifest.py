#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Release assets and web installer manifests (standard library only).

  make_manifest.py assets --version 0.1.0 --build esp32 --build-dir build/esp32 --out dist
      Copy one build's flash parts out of an ESP-IDF build directory under
      their release asset names, plus kazebridge32-<version>-<build>-flasher-args.json:
      ESP-IDF's flasher_args.json with the file names replaced by the asset
      names. The offsets travel with the release in that file.

      It also writes kazebridge32-<version>-<build>-factory.bin: every part
      merged into one image that starts at flash offset 0, the gaps filled
      with 0xFF, so a first install with esptool or another flashing tool
      writes one file at 0x0. It covers nvs, so it erases the settings.

  make_manifest.py factory --version 0.1.0 --assets DIR
      Write the factory image of every build found in a release's assets.

  make_manifest.py site --version 0.1.0 --assets DIR --out site/firmware
                        [--base-url https://example.org/firmware/]
      From a release's assets (every build found in DIR), lay out
      <out>/<version>/<build>/ and write the ESP Web Tools manifests
      <out>/manifest.json (ESP32, ESP32-S3, ESP32-C6, 8 MB flash) and
      <out>/manifest-4mb.json (classic ESP32, 4 MB flash, HomeKit only).
      With --base-url, the URL <out>/ is served at, it also writes
      <out>/release.json, which official images read to find updates: the
      release's own release.json from DIR, with the images' addresses
      moved to the site's copies.

  make_manifest.py site --channel beta --version 0.5.0-beta.1 --assets DIR --out site/firmware
                        --base-url https://example.org/firmware/
      A beta release (a pre-release on GitHub): lay out its parts the same
      way, and write only <out>/beta.json, which the Beta channel reads
      (KB_OTA_BETA_URL). The installer manifests and release.json stay the
      stable release's.

  make_manifest.py newer A B
      Exit 0 when version A is newer than B, as bridges order versions
      (kb_version_compare: a pre-release sorts before its release, and
      "beta.10" after "beta.9"), 1 otherwise.

  make_manifest.py release-json --version 0.1.0 --assets DIR --repo OWNER/REPO
                                --notes FILE --out DIR/release.json
      The small file bridges read to find updates, attached to the release
      (releases/latest/download/release.json, where 0.1.0 looks; later
      versions read the site's copy, see site): a release in the shape of
      GitHub's API, with the tag, the notes and only the app images
      (kazebridge32-<version>-<build>.bin) of every build found in DIR.
      GitHub's own API answer grows with every asset, past what a bridge
      reads, so bridges don't use it.

Offsets are never hardcoded here: they come from flasher_args.json. The
manifests list separate parts, never the factory image, so a reinstall that
keeps the data leaves nvs alone (docs/firmware-update.md). The site copies
the factory images next to the parts for the esptool instructions.
"""

import argparse
import json
import os
import re
import shutil
import sys

# manifest: name. ESP Web Tools offers an install as an update (no erase,
# settings kept) only when the bridge reports this firmware name over Improv
# Serial. The 4 MB build has a name of its own: its partition table differs,
# so moving a bridge between the two layouts must go the new-install way,
# where the installer asks about erasing.
MANIFESTS = {
    "manifest.json": "KazeBridge32",
    "manifest-4mb.json": "KazeBridge32 (4 MB)",
}

# The installer waits this long after flashing for the first boot to answer
# Improv. A first boot creates the pairing codes, so give it time.
IMPROV_WAIT_S = 30

# build: (esptool chip, ESP Web Tools chipFamily, image header chip ID, manifest)
# ESP Web Tools picks a build by chip family alone, so esp32 and esp32-4mb
# (both "ESP32") must live in different manifests.
BUILDS = {
    "esp32": ("esp32", "ESP32", 0x0000, "manifest.json"),
    "esp32s3": ("esp32s3", "ESP32-S3", 0x0009, "manifest.json"),
    "esp32c6": ("esp32c6", "ESP32-C6", 0x000D, "manifest.json"),
    "esp32-4mb": ("esp32", "ESP32", 0x0000, "manifest-4mb.json"),
}

# flasher_args.json role key -> release asset suffix. The app has none: its
# asset name is the one network updates look for, fixed from the first release.
ROLES = (
    ("bootloader", "-bootloader"),
    ("partition-table", "-partition-table"),
    ("otadata", "-ota-data-initial"),
    ("app", ""),
)

VERSION_RE = re.compile(r"^[0-9]+\.[0-9]+\.[0-9]+([.+-][0-9A-Za-z.+-]+)?$")
APP_DESC_MAGIC = 0xABCD5432
SIZES = {"1MB": 1, "2MB": 2, "4MB": 4, "8MB": 8, "16MB": 16, "32MB": 32}


class Error(Exception):
    pass


def version_key(version):
    """Sort key for a version, ordered as bridges order them
    (kb_version_compare in components/kb_settings): numeric parts first,
    then a release after its pre-releases, which compare identifier by
    identifier, numbers by value and below words, a shorter list first.
    Build metadata after '+' is ignored."""
    core, _, pre = version.split("+", 1)[0].partition("-")
    nums = tuple(int(n) for n in core.split("."))
    if not pre:
        return (nums, 1, ())
    idents = tuple((0, int(i), "") if i.isdigit() else (1, 0, i) for i in pre.split("."))
    return (nums, 0, idents)


def asset_name(version, build, suffix, ext=".bin"):
    return "kazebridge32-%s-%s%s%s" % (version, build, suffix, ext)


def flasher_args_name(version, build):
    return asset_name(version, build, "-flasher-args", ".json")


def factory_name(version, build):
    return asset_name(version, build, "-factory")


def load_json(path):
    try:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError) as e:
        raise Error("%s: %s" % (path, e))


def write_json(path, data):
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2, ensure_ascii=False)
        f.write("\n")
    os.replace(tmp, path)


def parse_offset(value, where):
    try:
        return int(value, 0) if isinstance(value, str) else int(value)
    except ValueError:
        raise Error("%s: bad offset %r" % (where, value))


def header_flash_mb(path):
    """Flash size in MB from an ESP image header (high nibble of byte 3)."""
    with open(path, "rb") as f:
        head = f.read(4)
    if len(head) < 4 or head[0] != 0xE9:
        raise Error("%s: not an ESP image (no 0xE9 magic)" % path)
    code = head[3] >> 4
    if code > 5:
        raise Error("%s: unknown flash size code %d in the image header" % (path, code))
    return 1 << code


def flash_bytes(args, bootloader, where):
    """Flash size in bytes. Builds with RSA-signed apps (ESP32-S3, ESP32-C6)
    say "keep" in flasher_args.json, because rewriting a signed image header
    would break its signature; the bootloader header then carries the size
    the build was configured for. Otherwise the two must agree."""
    size = (args.get("flash_settings") or {}).get("flash_size", "")
    found = header_flash_mb(bootloader)
    if size == "keep":
        return found << 20
    if size not in SIZES:
        raise Error("%s: unknown flash_size %r" % (where, size))
    if SIZES[size] != found:
        raise Error("%s: flash_size %s, but the bootloader header says %dMB" % (where, size, found))
    return SIZES[size] << 20


def check_image(path, chip_id, role):
    """Sanity-check an ESP image header: magic, chip, and app vs. bootloader."""
    with open(path, "rb") as f:
        head = f.read(64)
    if len(head) < 0x30 or head[0] != 0xE9:
        raise Error("%s: not an ESP image (no 0xE9 magic)" % path)
    found = head[12] | head[13] << 8
    if found != chip_id:
        raise Error("%s: image is for chip ID %d, expected %d" % (path, found, chip_id))
    # The first segment of an app starts with esp_app_desc_t (magic word).
    is_app = int.from_bytes(head[0x20:0x24], "little") == APP_DESC_MAGIC
    if is_app != (role == "app"):
        raise Error("%s: expected %s image" % (path, "an app" if role == "app" else "a bootloader"))


def check_partition_table(path):
    with open(path, "rb") as f:
        head = f.read(2)
    if head != b"\xaa\x50":
        raise Error("%s: not a partition table" % path)


def read_parts(args, base, where):
    """Return [(role, offset, path)] from a flasher_args.json, sorted by offset."""
    parts = []
    for role, _ in ROLES:
        entry = args.get(role)
        if not isinstance(entry, dict) or "offset" not in entry or "file" not in entry:
            raise Error("%s: no %r entry" % (where, role))
        if str(entry.get("encrypted", "false")).lower() != "false":
            raise Error("%s: %s is encrypted; the installer writes plain images" % (where, role))
        path = os.path.normpath(os.path.join(base, entry["file"]))
        if not os.path.isfile(path):
            raise Error("%s: %s file missing: %s" % (where, role, path))
        parts.append((role, parse_offset(entry["offset"], where), path))
    # Anything else in flash_files would be left out of the installer.
    named = {os.path.normpath(os.path.join(base, f)) for f in (args.get("flash_files") or {}).values()}
    extra = sorted(named - {p for _, _, p in parts})
    if extra:
        raise Error("%s: flash_files has parts the release does not name: %s" % (where, ", ".join(extra)))
    parts.sort(key=lambda p: p[1])
    size = flash_bytes(args, [p for r, _, p in parts if r == "bootloader"][0], where)
    for (role, off, path), nxt in zip(parts, parts[1:] + [(None, size, None)]):
        end = off + os.path.getsize(path)
        if end > nxt[1]:
            raise Error("%s: %s (0x%x-0x%x) runs into %s at 0x%x"
                        % (where, role, off, end, nxt[0] or "the end of flash", nxt[1]))
    return parts


def check_build(build, args, parts, where):
    chip, _, chip_id, _ = BUILDS[build]
    found = (args.get("extra_esptool_args") or {}).get("chip")
    if found != chip:
        raise Error("%s: built for %r, but %s is %r" % (where, found, build, chip))
    for role, _, path in parts:
        if role == "partition-table":
            check_partition_table(path)
        elif role != "otadata":
            check_image(path, chip_id, role)


def write_factory(parts, dest):
    """Merge the parts into one image from flash offset 0: what flash holds
    after writing each part at its offset onto erased flash."""
    end = max(off + os.path.getsize(path) for _, off, path in parts)
    image = bytearray(b"\xff" * end)
    for _, off, path in parts:
        with open(path, "rb") as f:
            data = f.read()
        image[off:off + len(data)] = data
    tmp = dest + ".tmp"
    with open(tmp, "wb") as f:
        f.write(image)
    os.replace(tmp, dest)
    print("wrote %s (%d bytes, from 0x0)" % (dest, end))


def cmd_assets(opts):
    build, version = opts.build, opts.version
    src = os.path.join(opts.build_dir, "flasher_args.json")
    args = load_json(src)
    parts = read_parts(args, opts.build_dir, src)
    check_build(build, args, parts, src)
    app = [p for r, _, p in parts if r == "app"][0]
    if "unsigned" in os.path.basename(app):
        raise Error("%s: the app part is the unsigned image" % src)

    os.makedirs(opts.out, exist_ok=True)
    out = dict(args)
    files = {}
    for role, suffix in ROLES:
        name = asset_name(version, build, suffix)
        path = [p for r, _, p in parts if r == role][0]
        shutil.copyfile(path, os.path.join(opts.out, name))
        out[role] = dict(args[role], file=name)
        files[args[role]["offset"]] = name
        print("  %-10s %s  <- %s" % (args[role]["offset"], name, os.path.relpath(path, opts.build_dir)))
    out["flash_files"] = files
    dest = os.path.join(opts.out, flasher_args_name(version, build))
    write_json(dest, out)
    print("wrote", dest)
    write_factory(read_parts(out, opts.out, dest), os.path.join(opts.out, factory_name(version, build)))


def cmd_factory(opts):
    found = 0
    for build in BUILDS:
        src = os.path.join(opts.assets, flasher_args_name(opts.version, build))
        if not os.path.isfile(src):
            continue
        args = load_json(src)
        parts = read_parts(args, opts.assets, src)
        check_build(build, args, parts, src)
        write_factory(parts, os.path.join(opts.assets, factory_name(opts.version, build)))
        found += 1
    if not found:
        raise Error("%s: no build of %s" % (opts.assets, opts.version))


def cmd_site(opts):
    version = opts.version
    beta = opts.channel == "beta"
    if opts.base_url and not opts.base_url.startswith("https://"):
        raise Error("--base-url: an https:// address, not %r" % opts.base_url)
    if beta and not opts.base_url:
        raise Error("--channel beta writes beta.json, which needs --base-url")
    builds = {m: [] for m in MANIFESTS}
    for build, (_, family, _, manifest) in BUILDS.items():
        src = os.path.join(opts.assets, flasher_args_name(version, build))
        if not os.path.isfile(src):
            print("no %s build in %s, skipped" % (build, opts.assets))
            continue
        args = load_json(src)
        parts = read_parts(args, opts.assets, src)
        check_build(build, args, parts, src)
        if any(b["chipFamily"] == family for b in builds[manifest]):
            raise Error("%s: two %s builds; ESP Web Tools would take the first" % (manifest, family))

        dest = os.path.join(opts.out, version, build)
        os.makedirs(dest, exist_ok=True)
        entry = []
        for _, offset, path in parts:
            name = os.path.basename(path)
            shutil.copyfile(path, os.path.join(dest, name))
            entry.append({"path": "%s/%s/%s" % (version, build, name), "offset": offset})
        builds[manifest].append({"chipFamily": family, "parts": entry})
        # The factory image, for the esptool instructions only: the
        # installer writes the parts, which can leave nvs alone.
        factory = os.path.join(opts.assets, factory_name(version, build))
        if os.path.isfile(factory):
            shutil.copyfile(factory, os.path.join(dest, os.path.basename(factory)))

    if not builds["manifest.json"]:
        raise Error("%s: no ESP32, ESP32-S3 or ESP32-C6 build for %s" % (opts.assets, version))
    if beta:
        # The installer keeps offering the stable release: its manifests and
        # release.json are left as they are.
        write_site_release(opts, version, "beta.json")
        return
    for manifest in MANIFESTS:
        path = os.path.join(opts.out, manifest)
        if not builds[manifest]:
            if os.path.exists(path):
                os.remove(path)
            continue
        write_json(path, {
            "name": MANIFESTS[manifest],
            "version": version,
            "new_install_prompt_erase": True,
            "new_install_improv_wait_time": IMPROV_WAIT_S,
            "builds": builds[manifest],
        })
        print("wrote %s (%s)" % (path, ", ".join(b["chipFamily"] for b in builds[manifest])))
    if opts.base_url:
        write_site_release(opts, version)


def write_site_release(opts, version, file_name="release.json"):
    base = opts.base_url if opts.base_url.endswith("/") else opts.base_url + "/"
    src = os.path.join(opts.assets, "release.json")
    rel = load_json(src) if os.path.isfile(src) else {}
    if rel and rel.get("tag_name") != version:
        raise Error("%s is for %r, not %s" % (src, rel.get("tag_name"), version))
    assets = []
    for build in sorted(BUILDS):
        name = asset_name(version, build, "")
        image = os.path.join(opts.out, version, build, name)
        if os.path.isfile(image):
            # The size, as GitHub lists it: the site sends images in chunks,
            # without a length, so bridges show progress from this.
            assets.append({"name": name, "browser_download_url": "%s%s/%s/%s" % (base, version, build, name),
                           "size": os.path.getsize(image)})
    path = os.path.join(opts.out, file_name)
    write_json(path, {
        "tag_name": version,
        "name": rel.get("name", version),
        "body": rel.get("body", ""),
        "assets": assets,
    })
    size = os.path.getsize(path)
    print("wrote %s (%d bytes, %d images)" % (path, size, len(assets)))
    if size > 8192:
        raise Error("%s is %d bytes; keep the release notes short" % (path, size))


def cmd_release_json(opts):
    names = sorted(asset_name(opts.version, b, "") for b in BUILDS
                   if os.path.isfile(os.path.join(opts.assets, asset_name(opts.version, b, ""))))
    if not names:
        raise Error("%s: no app image of version %s" % (opts.assets, opts.version))
    if not re.match(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$", opts.repo):
        raise Error("--repo: OWNER/REPO, not %r" % opts.repo)
    try:
        with open(opts.notes, "r", encoding="utf-8") as f:
            notes = f.read().strip()
    except OSError as e:
        raise Error("%s: %s" % (opts.notes, e))
    base = "https://github.com/%s/releases/download/%s/" % (opts.repo, opts.version)
    write_json(opts.out, {
        "tag_name": opts.version,
        "name": opts.version,
        "body": notes,
        "assets": [{"name": n, "browser_download_url": base + n,
                    "size": os.path.getsize(os.path.join(opts.assets, n))} for n in names],
    })
    size = os.path.getsize(opts.out)
    print("wrote %s (%d bytes, %s)" % (opts.out, size, ", ".join(names)))
    # Bridges read at most 48 KB; stay far below it.
    if size > 8192:
        raise Error("%s is %d bytes; keep the release notes short" % (opts.out, size))


def cmd_newer(opts):
    for v in (opts.a, opts.b):
        if not VERSION_RE.match(v):
            raise Error("%r is not a version like 0.1.0" % v)
    return 0 if version_key(opts.a) > version_key(opts.b) else 1


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="cmd")
    a = sub.add_parser("assets", help="stage one build's release assets")
    a.add_argument("--version", required=True)
    a.add_argument("--build", required=True, choices=sorted(BUILDS))
    a.add_argument("--build-dir", required=True, help="ESP-IDF build directory")
    a.add_argument("--out", required=True, help="directory for the release assets")
    f = sub.add_parser("factory", help="write the factory images of a release's builds")
    f.add_argument("--version", required=True)
    f.add_argument("--assets", required=True, help="directory holding the release assets")
    s = sub.add_parser("site", help="lay out a release for the web installer")
    s.add_argument("--version", required=True)
    s.add_argument("--assets", required=True, help="directory holding the release assets")
    s.add_argument("--out", required=True, help="the site's firmware/ directory")
    s.add_argument("--base-url", help="the https:// URL the firmware/ directory is served at; writes release.json")
    s.add_argument("--channel", choices=("stable", "beta"), default="stable",
                   help="beta: a pre-release, written to beta.json only")
    n = sub.add_parser("newer", help="exit 0 when version A is newer than B")
    n.add_argument("a")
    n.add_argument("b")
    r = sub.add_parser("release-json", help="write the release.json bridges read")
    r.add_argument("--version", required=True)
    r.add_argument("--assets", required=True, help="directory holding the release assets")
    r.add_argument("--repo", required=True, help="OWNER/REPO the release is published in")
    r.add_argument("--notes", required=True, help="file with the release notes ('- ' bullets)")
    r.add_argument("--out", required=True, help="the file to write")
    opts = p.parse_args(argv)
    if not opts.cmd:
        p.print_help()
        return 2
    if opts.cmd == "newer":
        try:
            return cmd_newer(opts)
        except Error as e:
            print("error: %s" % e, file=sys.stderr)
            return 2
    if not VERSION_RE.match(opts.version):
        print("error: %r is not a version like 0.1.0" % opts.version, file=sys.stderr)
        return 2
    try:
        {"assets": cmd_assets, "factory": cmd_factory, "site": cmd_site, "release-json": cmd_release_json}[opts.cmd](opts)
    except Error as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
