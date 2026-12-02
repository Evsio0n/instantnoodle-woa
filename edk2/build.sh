#!/bin/sh
# SPDX-License-Identifier: MIT
# Build the source-only board library and the three ACPI tables.
set -eu
if [ "$#" -ne 2 ]; then
    echo "usage: $0 /path/to/Mu-Silicium /path/to/output" >&2
    exit 2
fi
src=$(CDPATH= cd "$(dirname "$0")" && pwd)
headers="$1/Mu_Basecore/MdePkg/Include"
out=$2
test -f "$headers/Uefi.h"
mkdir -p "$out"
iasl -p "$out/Touch" -tc "$src/InstantnoodlePkg/Acpi/Touch.asl"
iasl -p "$out/Pcie0Resources" -tc "$src/InstantnoodlePkg/Acpi/Pcie0Resources.asl"
python3 "$src/make-mcfg.py" "$out/Mcfg.aml"
clang --target=aarch64-unknown-windows -ffreestanding -fno-stack-protector \
    -mgeneral-regs-only -fshort-wchar -O2 -Wall -Wextra -Werror \
    -I"$headers" -I"$headers/AArch64" -I"$src/InstantnoodlePkg/Include" \
    -c "$src/InstantnoodlePkg/Library/Sy771HandoffLib/Sy771Handoff.c" -o "$out/Sy771Handoff.obj"
llvm-ar rcs "$out/Sy771Handoff.lib" "$out/Sy771Handoff.obj"
