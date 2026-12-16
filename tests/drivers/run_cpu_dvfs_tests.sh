#!/bin/sh
# Host ASan/UBSan tests for cpu_dvfs_governor.hpp (ARM idle <-> boost governor
# state machine, hysteresis, caps, load accounting, PMIC/text parsers).
#   sh tests/drivers/run_cpu_dvfs_tests.sh
set -eu
H=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC=$(dirname -- "$H")
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
/usr/bin/clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -Wconversion -Wsign-conversion \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -I "$SRC/../drivers/power" "$H/cpu_dvfs_host_test.cpp" -o "$W/cpu_dvfs_host_test"
"$W/cpu_dvfs_host_test"
