#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined \
    -I"${1:?missing kernel object directory}" -Ikernel/runtime tests/drivers/kpi.cpp -o "$work/kpi"
"$work/kpi"
