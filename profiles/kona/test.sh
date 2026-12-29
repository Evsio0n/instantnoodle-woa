#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
clang -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined op8gov/test_thermal_zones.c -o "$tmp/zones"
"$tmp/zones"
python3 -B op8gov/test_rise.py
