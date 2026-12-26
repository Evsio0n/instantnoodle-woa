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
srcs="src/Acpi_DeviceData.c src/Acpi_GpuStates.c src/Acpi_Object.c src/Acpi_SmmuResources.c
      src/PEP_Bcm.c src/PEP_CpuPpm.c src/PEP_DState_Mgmt.c src/PEP_DisplayRequest.c
      src/PEP_DisplaySchema.c src/PEP_Driver.c src/PEP_ExtSource.c src/PEP_Feature.c
      src/PEP_GccReport.c src/PEP_GmuPrepare.c src/PEP_IdleWork.c src/PEP_Links.c
      src/PEP_Main.c src/PEP_Monitor.c src/PEP_Owner.c src/PEP_Perf.c
      src/PEP_QcdxPrivate.c src/PEP_ResourceInterface.c src/PEP_DpClock.c src/PEP_RotPrepare.c src/PEP_Rpmh.c
      src/PEP_SleepStats.c src/PEP_Thermal.c src/PEP_Utilities.c src/PEP_Wd.c
      src/Rpmh_CmdDb.c src/Rpmh_Rsc.c src/Rpmh_Vote.c
      ../common/op8wd.c"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
objs=
for s in $srcs; do
  o="$tmp/$(basename "$s" .c).obj"
  "$CLANG" --target=aarch64-pc-windows-msvc -O2 -ffreestanding -fms-compatibility -fms-extensions \
    -fstack-protector-strong -Iinc -I../common -D_KERNEL_MODE -D_ARM64_=1 -DARM64 -DWINNT=1 \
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
"$LLVM_RC" /fo "$tmp/version.res" package/version.rc
"$LLVM_CVTRES" /machine:arm64 /timestamp:0 /out:"$tmp/version.obj" "$tmp/version.res"
objs="$objs $tmp/version.obj"

# A fixed object order together with /Brepro makes the output reproducible.
objs=$(for o in $objs; do echo "$o"; done | LC_ALL=C sort)
# shellcheck disable=SC2086 # $objs is a list of paths without spaces (mktemp)
"$LLD_LINK" /machine:arm64 /driver /subsystem:native,10.00 /osversion:10.0 \
  /version:1.0 /base:0x1c0000000 /fixed:no /entry:FxDriverEntry /nodefaultlib /dynamicbase /nxcompat \
  /guard:cf /tsaware:no /integritycheck /opt:ref /opt:icf /release /Brepro /out:op8pep.sys $objs \
  "$lib/BufferOverflowFastFailK.lib" "$wdflib/WdfDriverEntry.lib" "$wdflib/WdfLdr.lib" \
  "$lib/hal.lib" "$lib/ntoskrnl.lib"
shasum -a 256 op8pep.sys
