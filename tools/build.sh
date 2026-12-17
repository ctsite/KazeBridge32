#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Build one firmware variant. Source tools/env.sh first.
#
#   tools/build.sh <variant> [idf.py arguments...]
#
# Variants:
#   esp32       classic ESP32, 8 MB flash, HomeKit and Matter
#   esp32-4mb   classic ESP32, 4 MB flash, HomeKit only (custom build)
#   esp32s3     ESP32-S3, 8 MB flash, HomeKit and Matter
#   esp32c6     ESP32-C6, 8 MB flash, HomeKit and Matter
#
# Examples:
#   tools/build.sh esp32-4mb build
#   tools/build.sh esp32-4mb -p /dev/cu.usbserial-0001 flash monitor
#
# The build directory is build/<variant>, or $KB_BUILD_ROOT/<variant>.

set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(dirname "$here")"

variant="${1:-}"
[ -n "$variant" ] || { sed -n '4,20p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
shift
[ $# -gt 0 ] || set -- build

defaults="$root/config/sdkconfig.defaults"
case "$variant" in
    esp32)      target=esp32;   matter=1; psram=1; extra="config/sdkconfig.defaults.matter" ;;
    esp32-4mb)  target=esp32;   matter=0; psram=0; extra="config/sdkconfig.defaults.4mb" ;;
    esp32s3)    target=esp32s3; matter=1; psram=1; extra="config/sdkconfig.defaults.matter" ;;
    esp32c6)    target=esp32c6; matter=1; psram=0; extra="config/sdkconfig.defaults.matter" ;;
    *) echo "unknown variant: $variant" >&2; exit 2 ;;
esac

[ -n "${IDF_PATH:-}" ] || { echo "source tools/env.sh first" >&2; exit 1; }

# A custom build without Matter (KB_MATTER 0 in config/) leaves out the
# Matter stack and its defaults on 8 MB variants too.
if [ "$matter" = 1 ] && [ "$(python3 "$here/kb_config.py" get KB_MATTER)" = 0 ]; then
    matter=0
    extra=""
fi
# PSRAM on the 8 MB ESP32 and ESP32-S3 builds, with its chip's own file
# (sdkconfig.defaults.psram.<target>, which ESP-IDF adds by itself). The
# 4 MB build is always reduced, and the ESP32-C6 has no PSRAM.
all_defaults="$defaults"
[ "$psram" = 0 ] || all_defaults="$all_defaults;$root/config/sdkconfig.defaults.psram"
[ -z "$extra" ] || all_defaults="$all_defaults;$root/$extra"

# Development signing keys: generated once, never committed (/keys/ is
# git-ignored). Release builds are signed in CI with the project key.
mkdir -p "$root/keys"
if [ "$target" = esp32 ] && [ ! -f "$root/keys/signing_key_ecdsa.pem" ]; then
    espsecure.py generate_signing_key --version 1 "$root/keys/signing_key_ecdsa.pem"
fi
if [ "$target" != esp32 ] && [ ! -f "$root/keys/signing_key_rsa3072.pem" ]; then
    espsecure.py generate_signing_key --version 2 --scheme rsa3072 "$root/keys/signing_key_rsa3072.pem"
fi

build_dir="${KB_BUILD_ROOT:-$root/build}/$variant"
export KB_WITH_MATTER=$matter

cd "$root"
exec idf.py -B "$build_dir" \
    -D IDF_TARGET="$target" \
    -D SDKCONFIG="$build_dir/sdkconfig" \
    -D SDKCONFIG_DEFAULTS="$all_defaults" \
    -D KB_WITH_MATTER=$matter \
    "$@"
