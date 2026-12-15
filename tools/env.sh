# SPDX-License-Identifier: GPL-3.0-or-later
#
# Source this file to get a shell that can build KazeBridge32:
#
#   . tools/env.sh
#
# It activates the pinned ESP-IDF and esp-matter installed by
# tools/setup_sdks.sh (default location ~/esp, override with KB_SDK_DIR).

KB_SDK_DIR="${KB_SDK_DIR:-$HOME/esp}"
_kb_here="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" && pwd)"
. "$_kb_here/sdk_versions.sh"

# ESP-IDF's Python environment is tied to the interpreter that created it.
if [ -z "$KB_PYTHON" ] && [ -x /opt/homebrew/opt/python@3.12/libexec/bin/python3 ]; then
    KB_PYTHON=/opt/homebrew/opt/python@3.12/libexec/bin/python3
fi
if [ -n "$KB_PYTHON" ]; then
    export PATH="$(dirname "$KB_PYTHON"):$PATH"
fi

export IDF_PATH="$KB_SDK_DIR/esp-idf-$KB_IDF_VERSION"
export ESP_MATTER_PATH="$KB_SDK_DIR/esp-matter"
export HOMEKIT_PATH="$KB_SDK_DIR/esp-homekit-sdk"

. "$IDF_PATH/export.sh" > /dev/null 2>&1
. "$ESP_MATTER_PATH/export.sh" > /dev/null 2>&1 || true

# Cache the Matter build between runs.
export IDF_CCACHE_ENABLE=1
unset _kb_here
echo "KazeBridge32: ESP-IDF $KB_IDF_VERSION, esp-matter $KB_MATTER_BRANCH, esp-homekit-sdk ${KB_HOMEKIT_COMMIT:0:7}"
