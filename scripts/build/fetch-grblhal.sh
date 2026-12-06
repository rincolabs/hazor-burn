#!/usr/bin/env bash
set -euo pipefail

# Populates 3rdparty/grblhal/ with the grblHAL firmware sources the embedded
# simulator compiles against (src/machine/simulator/).
#
# This is deliberately a SEPARATE script rather than a step inside
# scripts/build.sh --prepare: preparation in this repository is validation-only
# and must never download third-party code (scripts/build/prepare.sh). So the
# one-time fetch lives here, and --prepare only checks the result.
#
# Run once per checkout (and again after bumping a commit in versions.sh):
#
#   ./scripts/build/fetch-grblhal.sh
#
# The commits come from versions.sh and are verified after checkout; a cache
# sitting at a different commit is an error rather than something to overwrite
# silently. Delete the directory to re-fetch.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=common.sh
source "$ROOT_DIR/scripts/build/common.sh"

GRBLHAL_DIR="$THIRD_PARTY_DIR/grblhal"
PATCH_DIR="$ROOT_DIR/scripts/build/patches"

fetch_one() {
    local name="$1" url="$2" commit="$3" destination="$GRBLHAL_DIR/$1"

    if [[ -d "$destination/.git" ]]; then
        local current
        current="$(git -C "$destination" rev-parse HEAD)"
        if [[ "$current" == "$commit" ]]; then
            log "$name already at $commit"
            return
        fi
        die "$destination is at $current, expected $commit — remove it to re-fetch"
    fi

    log "fetching $name at $commit"
    checkout_pinned_source "$url" "$commit" "$destination"
}

# The few upstream defects that only an EMBEDDED firmware reaches, carried as
# tracked patches because 3rdparty/ itself is not in git. Each patch file opens
# with why it exists and what it was verified against; read it before touching
# anything here.
#
# Idempotent, because this script also runs over an existing checkout: a patch
# that is already applied is left alone, and one that no longer applies is an
# error rather than something to force -- usually that means the pinned commit
# moved and upstream fixed the defect itself, in which case the patch should be
# deleted rather than coerced.
apply_patch() {
    local destination="$GRBLHAL_DIR/$1" patch="$PATCH_DIR/$2"

    [[ -f "$patch" ]] || die "missing patch $patch"

    if git -C "$destination" apply --reverse --check "$patch" 2>/dev/null; then
        log "$2 already applied"
        return
    fi

    if ! git -C "$destination" apply --check "$patch" 2>/dev/null; then
        die "$2 no longer applies to $destination — check whether upstream fixed it (see the patch header) and drop the patch if so"
    fi

    log "applying $2"
    git -C "$destination" apply "$patch"
}

require_command git
mkdir -p "$GRBLHAL_DIR"

# The directory names matter: the core's own headers are included as
# "grbl/hal.h", and the SD card plugin includes them the same way, so the
# include root is 3rdparty/grblhal/ and the core must sit in grbl/ underneath
# it. This mirrors the upstream Simulator layout (src/grbl, src/sdcard), which
# is also what keeps future upstream merges mechanical.
fetch_one grbl "$HAZOR_GRBLHAL_CORE_GIT_URL" "$HAZOR_GRBLHAL_CORE_COMMIT"
fetch_one sdcard "$HAZOR_GRBLHAL_SDCARD_GIT_URL" "$HAZOR_GRBLHAL_SDCARD_COMMIT"

apply_patch grbl grbl-core-nvs-buffer-free-clears-pointer.patch

log "grblHAL sources ready under $GRBLHAL_DIR"
