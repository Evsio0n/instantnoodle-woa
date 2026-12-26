#!/bin/sh
# SPDX-License-Identifier: MIT
# Host tests of the portable part (src/core). run.sh [MODEM_A.img EFS.img FILES]: a copy of the phone's own modem_a partition,
# an EFS stand-in (any file of a few MB) and a folder with files extracted from modem_a (mtools) for the three tests that
# read them. Those copies are private to a phone and not part of this repository; without them the three are left out.
set -eu
cd "$(dirname "$0")"
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
flags="-std=gnu11 -O1 -g -w -fsanitize=address,undefined -I../src -I../src/core -I../../.."
parts=$(ls ../src/core/*.c | grep -v -e /run.c -e /mhi_host.c)
nosat=$(ls ../src/core/*.c | grep -v -e /run.c -e /mhi_host.c -e /sat.c)
build() { name=$1; shift; ${CC:-cc} $flags "test_$name.c" "$@" -o "$out/$name"; }
for t in cell phone; do build $t $parts & done                      # these and the next stand in for the MHI host themselves
for t in data diag proto; do build $t $nosat & done
for t in cycle link mbim sim; do build $t $parts ../src/core/mhi_host.c & done
build fat $parts ../src/core/mhi_host.c & build run $parts ../src/core/run.c ../src/core/mhi_host.c & build mhi ../src/core/mhi_host.c &
wait
check() { name=$1; if "$out/$@" > "$out/$name.log" 2>&1; then echo "$name: ok"; else echo "$name: FAILED"; tail -5 "$out/$name.log"; : > "$out/failed"; fi; }
for t in cell cycle data diag link mbim mhi phone sim; do check $t & done
if [ $# -eq 3 ]; then check fat "$1" "$3" & check proto "$1" "$2" & check run "$1" & else echo "fat, proto, run: left out (no copy of modem_a)"; fi
wait
[ ! -e "$out/failed" ]
