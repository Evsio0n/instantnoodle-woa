#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
clang -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined op8gov/test_thermal_zones.c -o "$tmp/zones"
"$tmp/zones"
python3 -B op8gov/test_rise.py

for name in test_clock test_vcm_live test_vcm_rate test_vcm_recovery; do
    clang -O1 -std=c11 -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-parameter \
        -fsanitize=address,undefined -Icommon -Iop8pep/inc -DOP8_VCM_BW=2 -DOP8_VCM_RATE_V2=1 \
        "op8venus/$name.c" -o "$tmp/$name"
    "$tmp/$name"
done
