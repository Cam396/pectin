#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
root="$here/../.."
for suite in block media partition; do
    xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
        -I"$root/drivers/storage" -I"$root/kernel/runtime" -I"${1:-$root/build/output/work/objects}" \
        "$here/${suite}_host_test.cpp" -o "$tmp/$suite"
    "$tmp/$suite"
done
