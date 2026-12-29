#!/bin/sh
# SPDX-License-Identifier: MIT
# Compile the IN2010 DXE objects with caller-supplied board data.
set -eu
: "${MU:?set MU to a Mu-Silicium checkout}"
: "${OP8_CLOCK_INCLUDE:?directory containing the matching EFIClock.h}"
: "${OP8_AML:?directory with the four matching AML inputs listed in prepare_tables.py}"
src=$(cd "$(dirname "$0")" && pwd)
out=${1:-build/in2010/firmware}
mkdir -p "$out"
out=$(cd "$out" && pwd)
inc="$MU/Mu_Basecore/MdePkg/Include"
test -f "$OP8_CLOCK_INCLUDE/EFIClock.h"
python3 -B "$src/../../../acpi/in2010/build.py" "$out"
python3 -B "$src/prepare_tables.py" "$OP8_AML" "$out"
for name in Op8PepTabDxe Mem; do
    "${CLANG:-clang}" --target=aarch64-unknown-windows-msvc -ffreestanding -fno-builtin \
      -fno-stack-protector -fno-stack-check -fshort-wchar -mgeneral-regs-only \
      -mno-unaligned-access -Os -Wall -Werror -Wno-unused-function -Wno-unused-variable \
      -DOP8_ARC -DOP8_GPU587 -DOP8_SCAN_BCM -DOP8_VIDEO_FLOOR_ONLY \
      -I"$src" -I"$out" -I"$OP8_CLOCK_INCLUDE" -I"$inc" -I"$inc/AArch64" \
      -I"$MU/Mu_Basecore/MdeModulePkg/Include" \
      -c "$src/$name.c" -o "$out/$name.obj"
done
