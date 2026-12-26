#!/bin/sh
# SPDX-License-Identifier: MIT
# Build op8pep.sys (KMDF 1.15, ARM64) with clang and lld-link against the Windows 11 26100 WDK headers and libraries.
#
#   WDK=/path/to/Windows\ Kits/10 sh build.sh           compile, link -> op8pep.sys (unsigned)
#   WDK=/path/to/Windows\ Kits/10 sh build.sh --check   compile only
#
# WDK must contain Include/10.0.26100.0/{km,shared}, Include/wdf/kmdf/1.15, Lib/10.0.26100.0/km/ARM64 and
# Lib/wdf/kmdf/arm64/1.15. CLANG, LLD_LINK, LLVM_RC and LLVM_CVTRES pick other tool names (an LLVM clang that targets
# aarch64-pc-windows-msvc and LLVM 18 or newer tools were used on the development machine).
# The result is unsigned: sign it with your own test certificate before loading it with test signing enabled.
set -eu
cd "$(dirname "$0")"
: "${WDK:?set WDK to the Windows Kits 10 directory}"
CLANG=${CLANG:-clang}
LLD_LINK=${LLD_LINK:-lld-link}
LLVM_RC=${LLVM_RC:-llvm-rc}
LLVM_CVTRES=${LLVM_CVTRES:-llvm-cvtres}
inc="$WDK/Include/10.0.26100.0"
lib="$WDK/Lib/10.0.26100.0/km/ARM64"
wdflib="$WDK/Lib/wdf/kmdf/arm64/1.15"
srcs="src/acpi/device_data.c src/acpi/gpu_states.c src/acpi/object.c src/acpi/smmu_resources.c
      src/gpu/bcm.c src/cpu/cpu_ppm.c src/dstate.c src/display/display_request.c
      src/display/display_schema.c src/display/dp_clock.c src/driver.c src/ext_source.c src/feature.c
      src/report/gcc_report.c src/gpu/gmu_prepare.c src/idle_work.c src/links.c src/pep_main.c
      src/report/monitor.c src/owner.c src/cpu/perf.c src/gpu/qcdx_private.c src/resource_interface.c
      src/display/rot_prepare.c src/rpmh/rpmh_votes.c src/report/sleep_stats.c src/report/thermal.c
      src/utilities.c src/watchdog_client.c src/rpmh/cmd_db.c src/rpmh/rsc.c src/rpmh/vote.c
      ../../common/watchdog.c"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
objs=
for s in $srcs; do
  o="$tmp/$(basename "$s" .c).obj"
  "$CLANG" --target=aarch64-pc-windows-msvc -O2 -ffreestanding -fms-compatibility -fms-extensions \
    -fstack-protector-strong -Isrc -I../.. -D_KERNEL_MODE -D_ARM64_=1 -DARM64 -DWINNT=1 \
    -DNTDDI_VERSION=0x0a000010 -D_WIN32_WINNT=0x0a00 -DKMDF_VERSION_MAJOR=1 \
    -DKMDF_VERSION_MINOR=15 -DKMDF_MINIMUM_VERSION_REQUIRED=15 -DPOOL_ZERO_DOWN_LEVEL_SUPPORT \
    -isystem "$inc/km" -isystem "$inc/shared" -isystem "$inc/km/crt" \
    -isystem "$WDK/Include/wdf/kmdf/1.15" \
    -Wall -Wno-invalid-token-paste -Wno-pragma-pack -Wno-ignored-attributes -Wno-microsoft-anon-tag \
    -Wno-ignored-pragma-intrinsic -Wno-nonportable-include-path -Wno-unknown-pragmas -Wno-multichar -Werror \
    -c "$s" -o "$o"
  objs="$objs $o"
done
echo "compiled:$(for o in $objs; do printf ' %s' "$(basename "$o")"; done)"
[ "${1:-}" = "--check" ] && exit 0

# Version resource (1.2.21.0).
"$LLVM_RC" /fo "$tmp/version.res" version.rc
"$LLVM_CVTRES" /machine:arm64 /timestamp:0 /out:"$tmp/version.obj" "$tmp/version.res"
objs="$objs $tmp/version.obj"

# The fixed order of the sources together with /Brepro makes the output reproducible.
# shellcheck disable=SC2086 # $objs is a list of paths without spaces (mktemp)
"$LLD_LINK" /machine:arm64 /driver /subsystem:native,10.00 /osversion:10.0 \
  /version:1.0 /base:0x1c0000000 /fixed:no /entry:FxDriverEntry /nodefaultlib /dynamicbase /nxcompat \
  /guard:cf /tsaware:no /integritycheck /opt:ref /opt:icf /release /Brepro /out:op8pep.sys $objs \
  "$lib/BufferOverflowFastFailK.lib" "$wdflib/WdfDriverEntry.lib" "$wdflib/WdfLdr.lib" \
  "$lib/hal.lib" "$lib/ntoskrnl.lib"
shasum -a 256 op8pep.sys
