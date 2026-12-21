# SPDX-License-Identifier: GPL-3.0-or-later
#
# Pinned SDK versions. tools/setup_sdks.sh installs exactly these, and CI
# builds with them. Bump them together, and check the storage formats of
# ESP-IDF, esp-matter and esp-homekit-sdk before a release that changes
# them (docs/architecture.md#compatibility-across-versions).

KB_IDF_VERSION="v5.5.5"
KB_MATTER_BRANCH="release/v1.6"
KB_MATTER_COMMIT="762818cf74a1856f11bcec5bcd70133bc826f9ef"
KB_HOMEKIT_COMMIT="613f0a755eccfe7f1ec8f0163e70f151484e5d9b"
