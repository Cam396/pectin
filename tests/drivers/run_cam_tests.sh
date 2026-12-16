#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
OUT="$W/cam_rp1_host_test"
clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$DIR/cam_rp1_host_test.cpp" -o "$OUT"
"$OUT"
rm -f "$OUT"
