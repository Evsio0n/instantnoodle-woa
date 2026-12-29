#!/bin/sh
# SPDX-License-Identifier: MIT
# Build the IN2010 PM8150 button controller for GPIO Class Extension.
set -eu
: "${WDK:?set WDK to the Windows Kits 10 directory}"
out=${1:-build/keys}
mkdir -p "$out"
out=$(cd "$out" && pwd)
cd "$(dirname "$0")"
inc="$WDK/Include/10.0.26100.0"
lib="$WDK/Lib/10.0.26100.0/km/arm64"
wdf="$WDK/Lib/wdf/kmdf/arm64/1.15"
stub=${MSGPIOCLXSTUB:-"$lib/msgpioclxstub.lib"}
test -f "$stub" || { echo "Missing WDK msgpioclxstub.lib. Set MSGPIOCLXSTUB." >&2; exit 1; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if [ -n "${OP8_GPIO_RES:-}" ]; then
    cp "$OP8_GPIO_RES" "$tmp/version.res"
else
    "${LLVM_RC:-llvm-rc}" /fo "$tmp/version.res" version.rc
fi
"${CLANG:-clang}" --target=aarch64-pc-windows-msvc -O2 -ffreestanding -fms-compatibility -fms-extensions \
    -fstack-protector-strong -D_KERNEL_MODE -D_ARM64_=1 -DARM64 -DWINNT=1 -DNTDDI_VERSION=0x0a000010 -D_WIN32_WINNT=0x0a00 \
    -DKMDF_VERSION_MAJOR=1 -DKMDF_VERSION_MINOR=15 -DKMDF_MINIMUM_VERSION_REQUIRED=15 -Wall -Wno-unused-parameter -Werror \
    -isystem "$inc/km" -isystem "$inc/shared" -isystem "$inc/km/crt" -isystem "$WDK/Include/wdf/kmdf/1.15" \
    -c gpio.c -o "$tmp/gpio.obj"
"${GPIO_LLD:-${LLD_LINK:-lld-link}}" /machine:arm64 /driver /subsystem:native,10.00 /osversion:10.0 /fixed:no /tsaware:no \
    /entry:FxDriverEntry /nodefaultlib /dynamicbase /nxcompat /integritycheck /opt:ref /Brepro /release \
    /out:"$out/op8kgpio.sys" "$tmp/gpio.obj" "$tmp/version.res" "$stub" "$lib"/ntoskrnl.lib "$lib"/hal.lib \
    "$lib"/bufferoverflowfastfailk.lib "$lib"/libcntpr.lib "$wdf"/*.lib
cp op8kgpio.inf "$out/"
shasum -a 256 "$out/op8kgpio.sys"
