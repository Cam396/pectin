#!/bin/bash
# Build the BCM2712 24 MHz timebase helper from a pinned TF-A git archive.
set -euo pipefail
project="$(cd "$(dirname "$0")/../.." && pwd)"
archive="${PECTIN_INPUTS:-$project/inputs}/tf-a-2.16.0.tar.gz"
revision=87cc230066271910096e025cf07376dba6c361d8
stamp=$(gzip -dc "$archive" | (git get-tar-commit-id; cat >/dev/null))
test "$stamp" = "$revision" || { echo "Expected TF-A v2.16.0 git archive" >&2; exit 1; }
work="$project/build/tf-a"
mkdir -p "$work"
patch="$project/third_party/tf-a/timebase.patch"
key=$(cat "$archive" "$patch" | shasum -a256 | cut -d' ' -f1)
if [[ ! -f "$work/.revision" || "$(cat "$work/.revision")" != "$key" ]]; then
    tmp=$(mktemp -d "$project/build/.tfa.XXXXXX")
    trap 'rm -rf "$tmp"' EXIT
    if [[ "${PECTIN_SETUP:-}" == 1 ]]; then
        tar -xf "$archive" --strip-components 1 -C "$tmp"
    else
        tar -xf "$archive" -C "$tmp"
    fi
    (cd "$tmp" && patch -s -p1 --fuzz=0 < "$patch")
    echo "$key" > "$tmp/.revision"
    rm -rf "$work"
    mv "$tmp" "$work"
    trap - EXIT
fi
cd "$work"
gmake -j4 PLAT=rpi5 CROSS_COMPILE=aarch64-elf- BUILD_STRING=v2.16.0-dirty \
    AR=aarch64-elf-ar OC=aarch64-elf-objcopy OD=aarch64-elf-objdump
