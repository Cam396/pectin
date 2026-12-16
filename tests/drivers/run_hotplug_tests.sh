#!/bin/sh
# Host tests for display_hotplug.hpp (HDMI hot-plug: presence state machine, scanout mode choice,
# IOMobileFramebuffer notification table).
#   sh tests/drivers/run_hotplug_tests.sh
# Needs Apple clang++ (host). Writes only to a temporary directory.
set -eu
H=$(cd "$(dirname "$0")" && pwd); SRC=$(dirname "$H")
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
/usr/bin/clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I "$SRC/../platform/bcm2712" -I "$SRC/../drivers/display" "$H/hotplug_host_test.cpp" -o "$W/hptest"
"$W/hptest"
xcrun clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I "$SRC/../drivers/display" "$H/scanout_host_test.cpp" -o "$W/scanout"
"$W/scanout"
