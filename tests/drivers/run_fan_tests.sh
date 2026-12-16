#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root="$here/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
xcrun clang++ -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -I"$root/platform/bcm2712" -I"$root/drivers/wifi" -I"$root/drivers/sensors" \
    "$here/fan_test.cpp" -o "$work/fan"
pwm=/axi/pcie@1000120000/rp1/pwm@9c000
trip=/thermal-zones/cpu-thermal/trips/cpu-tepid
dtb="$work/boot.dtb"
for base in "${2%/*}"/bcm2712*rpi-*.dtb; do
    cp "$base" "$dtb"
    "$work/fan" "$dtb" disabled
    fdtput -t s "$dtb" /cooling_fan status okay
    fdtput -t s "$dtb" "$pwm" status okay
    "$work/fan" "$dtb" stock
done
fdtput -t i "$dtb" "$trip" temperature 54000
fdtput -t i "$dtb" "$trip" hysteresis 3000
fdtput -t i "$dtb" /cooling_fan cooling-levels 0 90 125 175 255
"$work/fan" "$dtb" custom
fdtput -d "$dtb" /cooling_fan rpm-regmap
"$work/fan" "$dtb" no-tach
fdtput -t i "$dtb" /cooling_fan cooling-levels 0 125 175 250
"$work/fan" "$dtb" invalid
fdtput -t i "$dtb" /cooling_fan cooling-levels 0 75 125 175 250
fdtput -t i "$dtb" /thermal-zones/cpu-thermal/cooling-maps/warm trip 42
"$work/fan" "$dtb" invalid
fdtput -t s "$dtb" /axi/pcie@1000120000/rp1/gpio@d0000/rp1_pwm1_gpio45 pins gpio44
"$work/fan" "$dtb" external
fdtput -r "$dtb" /cooling_fan
"$work/fan" "$dtb" unknown
echo 'PASS firmware fan discovery, thermal steps, tach, SMC directory and ownership'
