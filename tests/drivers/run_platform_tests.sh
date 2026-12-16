#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
root="$here/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -I"$root/platform/bcm2712" -I"$root/kernel/runtime" -I"${1:?missing kernel object directory}" \
    "$here/platform_host_test.cpp" -o "$work/platform"
"$work/platform"
# Discard the unused IOKit publishing path when testing the name formatter.
xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -Wl,-dead_strip \
    -I"$root/platform/bcm2712" -I"$root/kernel/runtime" -I"$1" \
    "$here/product_name_test.cpp" -o "$work/product-name"
"$work/product-name"
xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -I"$root/platform/bcm2712" "$here/mailbox_host_test.cpp" -o "$work/mailbox"
"$work/mailbox"
