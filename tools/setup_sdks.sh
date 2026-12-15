#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Install exactly the SDK versions pinned in tools/sdk_versions.sh, in the
# layout tools/env.sh expects:
#
#   ${KB_SDK_DIR:-$HOME/esp}/esp-idf-<version>    ESP-IDF, tools for esp32, esp32s3, esp32c6
#   ${KB_SDK_DIR:-$HOME/esp}/esp-matter           esp-matter at the pinned commit
#   ${KB_SDK_DIR:-$HOME/esp}/esp-homekit-sdk      esp-homekit-sdk at the pinned commit
#
# ESP-IDF's toolchains and Python environment go to ${IDF_TOOLS_PATH:-$HOME/.espressif}.
# Run it again at any time: an SDK that already works at the pinned version
# is skipped, also one installed by hand; a pinned commit that changed is
# fetched and installed. CI runs it on a cache miss.
#
#   tools/setup_sdks.sh            everything
#   tools/setup_sdks.sh --no-matter  ESP-IDF and esp-homekit-sdk only (the esp32-4mb build)
#
# Needs git, and the host packages ESP-IDF and esp-matter list for your OS
# (on Debian/Ubuntu: see .github/workflows/firmware.yml).

set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
. "$here/sdk_versions.sh"

KB_SDK_DIR="${KB_SDK_DIR:-$HOME/esp}"
KB_IDF_TARGETS="${KB_IDF_TARGETS:-esp32,esp32s3,esp32c6}"
with_matter=1
case "${1:-}" in
    "") ;;
    --no-matter) with_matter=0 ;;
    -h|--help) sed -n '4,20p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
esac

# Same interpreter rule as tools/env.sh: ESP-IDF's Python environment is tied
# to the interpreter that created it.
if [ -z "${KB_PYTHON:-}" ] && [ -x /opt/homebrew/opt/python@3.12/libexec/bin/python3 ]; then
    KB_PYTHON=/opt/homebrew/opt/python@3.12/libexec/bin/python3
fi
if [ -n "${KB_PYTHON:-}" ]; then
    export PATH="$(dirname "$KB_PYTHON"):$PATH"
fi

idf_dir="$KB_SDK_DIR/esp-idf-$KB_IDF_VERSION"
matter_dir="$KB_SDK_DIR/esp-matter"
homekit_dir="$KB_SDK_DIR/esp-homekit-sdk"
mkdir -p "$KB_SDK_DIR"

say() { printf '\n== %s\n' "$*"; }

# Check out <commit> of <url> in <dir>, shallow. A clone with local changes
# is never touched.
checkout_commit() {
    local url="$1" dir="$2" commit="$3"
    if [ -d "$dir/.git" ] && [ "$(git -C "$dir" rev-parse HEAD 2>/dev/null)" = "$commit" ]; then
        return 0
    fi
    if [ -d "$dir/.git" ]; then
        if [ -n "$(git -C "$dir" status --porcelain --untracked-files=no)" ]; then
            echo "$dir has local changes and is not at $commit; move it away and run again" >&2
            exit 1
        fi
    elif [ -e "$dir" ]; then
        echo "$dir exists but is not a git clone; move it away and run again" >&2
        exit 1
    else
        git init -q "$dir"
        git -C "$dir" remote add origin "$url"
    fi
    git -C "$dir" fetch --depth 1 origin "$commit"
    git -C "$dir" -c advice.detachedHead=false checkout -q --detach FETCH_HEAD
}

# Source ESP-IDF's export script; call it in a subshell only. The script is
# not written for nounset or errexit.
idf_export() {
    set +eu +o pipefail
    export IDF_PATH="$idf_dir"
    . "$idf_dir/export.sh" > /dev/null
}

# ESP-IDF works when its export script does and the compilers for both chip
# architectures are there: that covers the clone, the toolchains and the
# Python environment, also for an install made before this script.
idf_ok() {
    (
        idf_export 2> /dev/null || exit 1
        for tool in idf.py xtensa-esp32-elf-gcc xtensa-esp32s3-elf-gcc riscv32-esp-elf-gcc; do
            command -v "$tool" > /dev/null || exit 1
        done
    )
}

setup_idf() {
    if idf_ok; then
        say "ESP-IDF $KB_IDF_VERSION: installed"
        return
    fi
    say "ESP-IDF $KB_IDF_VERSION"
    if [ ! -d "$idf_dir/.git" ]; then
        git clone --depth 1 --branch "$KB_IDF_VERSION" --recursive --shallow-submodules \
            https://github.com/espressif/esp-idf.git "$idf_dir"
    fi
    local tag
    tag="$(git -C "$idf_dir" describe --tags --exact-match 2>/dev/null || true)"
    if [ "$tag" != "$KB_IDF_VERSION" ]; then
        echo "$idf_dir is at '${tag:-an untagged commit}', not $KB_IDF_VERSION" >&2
        exit 1
    fi
    git -C "$idf_dir" submodule update --init --recursive --depth 1
    ( cd "$idf_dir" && ./install.sh "$KB_IDF_TARGETS" )
    idf_ok || { echo "ESP-IDF $KB_IDF_VERSION does not export after installing" >&2; exit 1; }
}

setup_homekit() {
    if [ "$(git -C "$homekit_dir" rev-parse HEAD 2>/dev/null)" = "$KB_HOMEKIT_COMMIT" ]; then
        say "esp-homekit-sdk ${KB_HOMEKIT_COMMIT:0:7}: installed"
        return
    fi
    say "esp-homekit-sdk ${KB_HOMEKIT_COMMIT:0:7}"
    checkout_commit https://github.com/espressif/esp-homekit-sdk.git "$homekit_dir" "$KB_HOMEKIT_COMMIT"
    git -C "$homekit_dir" submodule update --init --recursive --depth 1
}

# esp-matter works when it is at the pinned commit, its bootstrap left gn
# behind, and its Python requirements are in ESP-IDF's environment.
matter_ok() {
    [ "$(git -C "$matter_dir" rev-parse HEAD 2>/dev/null)" = "$KB_MATTER_COMMIT" ] &&
        [ -x "$matter_dir/connectedhomeip/connectedhomeip/.environment/cipd/packages/pigweed/gn" ] &&
        ( idf_export 2> /dev/null && python -c 'import lark, stringcase, jinja2' 2> /dev/null )
}

setup_matter() {
    if matter_ok; then
        say "esp-matter ${KB_MATTER_COMMIT:0:7} ($KB_MATTER_BRANCH): installed"
        return
    fi
    say "esp-matter ${KB_MATTER_COMMIT:0:7} ($KB_MATTER_BRANCH)"
    checkout_commit https://github.com/espressif/esp-matter.git "$matter_dir" "$KB_MATTER_COMMIT"
    git -C "$matter_dir" submodule update --init --depth 1
    ( cd "$matter_dir/connectedhomeip/connectedhomeip" &&
        ./scripts/checkout_submodules.py --platform esp32 linux --shallow )
    # esp-matter installs its Python requirements into ESP-IDF's environment.
    (
        idf_export || exit 1
        cd "$matter_dir"
        ./install.sh --no-host-tool
    )
    matter_ok || { echo "esp-matter did not install its tools" >&2; exit 1; }
}

setup_idf
setup_homekit
[ "$with_matter" = 0 ] || setup_matter

say "Done. Build with:  . tools/env.sh && tools/build.sh <variant> build"
