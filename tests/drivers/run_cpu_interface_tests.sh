#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
xcrun clang -std=c11 -O1 -fsanitize=address,undefined -Wall -Wextra -Werror \
    -Ikernel/translation -Ikernel/shim tests/cpu/platform.c -o "$work/platform"
"$work/platform"
