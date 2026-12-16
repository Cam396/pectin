#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -I"$here/../../drivers/bluetooth" "$here/bluetooth_host_test.cpp" -o "$work/bluetooth"
"$work/bluetooth"
