#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for name in gpu_host gpu_service; do
    xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
        -I"$here/../../kernel/runtime" -I"${1:?missing kernel object directory}" \
        -I"$here/../../drivers/gpu" "$here/${name}_test.cpp" -o "$tmp/$name"
    "$tmp/$name"
done
