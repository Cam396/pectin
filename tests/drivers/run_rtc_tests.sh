#!/bin/sh
# Host ASan/UBSan tests for rtc_bcm2712.hpp (Raspberry Pi 5 DA9091 PMIC RTC mailbox framing,
# epoch/Y2038 filtering, backup battery telemetry formatting, and write-back rate limiting).
#   sh tests/drivers/run_rtc_tests.sh
set -eu
H=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC=$(dirname -- "$H")
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
/usr/bin/clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$SRC/../drivers/rtc" "$H/rtc_host_test.cpp" -o "$W/rtc_host_test"
"$W/rtc_host_test"
