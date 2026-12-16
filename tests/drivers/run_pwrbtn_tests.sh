#!/bin/sh
# Host ASan/UBSan tests for pwrbtn_bcm2712.hpp (Pi 5 power button debounce and HID encoding).
#   sh tests/drivers/run_pwrbtn_tests.sh
set -eu
H=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC=$(dirname -- "$H")
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
/usr/bin/clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$SRC/../drivers/power" "$H/pwrbtn_host_test.cpp" -o "$W/pwrbtn_host_test"
"$W/pwrbtn_host_test"
