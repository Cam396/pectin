#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
objects="${PECTIN_OUTPUT:-$PWD/build/output}/work/objects"
dtb="${PECTIN_INPUTS:-$PWD/inputs}/firmware/bcm2712-rpi-5-b.dtb"
failed=0
for test in tests/drivers/run_*.sh; do
    echo "== $test =="
    sh "$test" "$objects" "$dtb" || failed=1
done
exit "$failed"
