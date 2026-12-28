#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copies the emulator source (this repository without ps5/) into a build cache's source tree:
#   sync-eden-source.sh <source tree>
# Only what changed is copied, so the tree's package cache (.cache) and the objects built from it stay.
set -euo pipefail
export PATH=${EDEN_TOOLS_PATH:+$EDEN_TOOLS_PATH:}/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
tree=$1
src=$(cd -- "$root/.." && pwd)
[[ -f $src/CMakeLists.txt && -d $src/src/core ]] || { echo "The emulator source is missing in $src" >&2; exit 1; }

echo "== Eden source ($(git -C "$src" describe --always --dirty --abbrev=10))"
mkdir -p "$tree"
rsync -a --checksum --no-times --delete \
    --exclude=/.git --exclude=/.cache --exclude=/GIT-COMMIT --exclude=/GIT-REFSPEC --exclude=/build \
    --exclude=/ps5 --exclude=/ps5-native-app-boilerplate --exclude='/mihawk-*-review' \
    "$src"/ "$tree"/
git -C "$src" rev-parse HEAD > "$tree/GIT-COMMIT"
printf '%s\n' 'ps5-headless' > "$tree/GIT-REFSPEC"
