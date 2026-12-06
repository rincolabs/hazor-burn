#!/usr/bin/env bash
set -euo pipefail

# Populates 3rdparty/targets/<target>/pdfium/<version>/ with the prebuilt
# PDFium the PDF/AI importer loads at runtime
# (src/io/import/PdfVectorImportAdapter.cpp).
#
# This is deliberately a SEPARATE script rather than a step inside
# scripts/build.sh --prepare, for the same reason fetch-grblhal.sh is:
# preparation in this repository is validation-only and must never download
# third-party code (scripts/build/prepare.sh). So the one-time fetch lives
# here, and --prepare only checks the result.
#
# Run once per checkout (and again after bumping the build in versions.sh):
#
#   ./scripts/build/fetch-pdfium.sh                  # every target below
#   ./scripts/build/fetch-pdfium.sh windows-x86_64   # just one
#
# Both targets are fetched by default because the Windows package is
# cross-built from Linux on the same machine, and the build needs that
# target's headers to compile the adapter at all.
#
# PDFium is NOT linked. The adapter resolves the ~30 entry points it uses
# through QLibrary at runtime, so nothing here is needed at link time and a
# missing library degrades to "PDF disappears from the import filter" instead
# of an executable that will not start. What the build does need from this
# directory is include/, and the header and the binary must come from the SAME
# release: the loader checks signatures against the header at COMPILE time, so
# a mismatched pair is the one way to get a silently wrong call.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=common.sh
source "$ROOT_DIR/scripts/build/common.sh"

fetch_one() {
    local target="$1" archive url sha256 prefix destination runtime

    case "$target" in
        linux-x86_64)
            archive="$HAZOR_PDFIUM_LINUX_ARCHIVE"
            url="$HAZOR_PDFIUM_LINUX_URL"
            sha256="$HAZOR_PDFIUM_LINUX_SHA256"
            runtime="lib/libpdfium.so"
            ;;
        windows-x86_64)
            archive="$HAZOR_PDFIUM_WINDOWS_ARCHIVE"
            url="$HAZOR_PDFIUM_WINDOWS_URL"
            sha256="$HAZOR_PDFIUM_WINDOWS_SHA256"
            runtime="bin/pdfium.dll"
            ;;
        *)
            die "pdfium is not published for target '$target' (expected linux-x86_64 or windows-x86_64)"
            ;;
    esac

    prefix="$THIRD_PARTY_DIR/targets/$target/pdfium/$HAZOR_PDFIUM_VERSION"
    if [[ -f "$prefix/$runtime" && -f "$prefix/include/fpdfview.h" ]]; then
        log "pdfium $HAZOR_PDFIUM_VERSION already present for $target"
        return
    fi

    destination="$HAZOR_DOWNLOAD_DIR/$target-$archive"
    log "fetching pdfium $HAZOR_PDFIUM_VERSION for $target"
    fetch_checked "$url" "$destination" "$sha256"

    # Extracted into a staging directory and moved into place only once it is
    # complete, so an interrupted run never leaves a half-populated prefix
    # that the next --prepare would happily validate.
    local staging="$prefix.incoming"
    [[ -e "$staging" ]] && safe_remove_tree "$staging" "$THIRD_PARTY_DIR"
    mkdir -p "$staging"
    tar -xzf "$destination" -C "$staging"
    require_file "$staging/$runtime" "pdfium runtime library in $archive"
    require_file "$staging/include/fpdfview.h" "pdfium public headers in $archive"
    [[ -e "$prefix" ]] && safe_remove_tree "$prefix" "$THIRD_PARTY_DIR"
    mkdir -p "$(dirname "$prefix")"
    mv -- "$staging" "$prefix"

    # write_provenance() stamps the target it was prepared for, which is the
    # one being fetched here rather than anything a build selected.
    TARGET="$target" write_provenance "$prefix" pdfium "$HAZOR_PDFIUM_VERSION" "$url" "$sha256"
    log "pdfium ready for $target under $prefix"
}

require_command curl
require_command tar
mkdir -p "$HAZOR_DOWNLOAD_DIR"

if [[ $# -gt 0 ]]; then
    for requested in "$@"; do
        fetch_one "$requested"
    done
else
    fetch_one linux-x86_64
    fetch_one windows-x86_64
fi
