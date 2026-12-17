#!/bin/sh
# Build op8pep.sys (KMDF 1.15, ARM64) with clang and lld-link against the Windows 11 26100 WDK headers and libraries.
#
#   WDK=/path/to/Windows\ Kits/10 sh build.sh           compile, link -> op8pep.sys (unsigned)
#   WDK=/path/to/Windows\ Kits/10 sh build.sh --check   compile only
#
# WDK must contain Include/10.0.26100.0/{km,shared}, Include/wdf/kmdf/1.15, Lib/10.0.26100.0/km/ARM64 and
# Lib/wdf/kmdf/arm64/1.15. CLANG, LLD_LINK, LLVM_RC and LLVM_CVTRES pick other tool names (an LLVM clang that targets
# aarch64-pc-windows-msvc and LLVM 18 or newer tools were used on the development machine).
# The flags below are the "desktop" profile that runs on the daily system (1.2.15.0); other profiles of the development
# tree (SPMI, BCL, EPSS transport, RAM-image GPU bring-up) are not included.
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
srcs="Framework/PEP/src/PEP_Bcm.c Framework/PEP/src/PEP_ResourceInterface.c Framework/PEP/src/acpi/SmmuResources.c
      Framework/PEP/src/PEP_Driver.c Framework/PEP/src/PEP_Main.c Framework/PEP/src/PEP_DState_Mgmt.c
      Framework/PEP/src/PEP_Feature.c Framework/PEP/src/PEP_Utilities.c
      Framework/PEP/src/acpi/AcpiObject.c Framework/PEP/src/acpi/Acpi_DeviceData.c
      gpu0-display/display.c gpu0-display/bridge.c Framework/PEP/src/PEP_Wd.c Framework/PEP/src/PEP_QcdxPrivate.c"
# What each switch turns on is listed in README.md.
profile="-DOP8_POFX_HOLD_WORKER=1 -DOP8_DISPLAY_CAPTURE=1 -DOP8_DESKTOP_GCC=1 -DOP8_DESKTOP_BCM_LINK=1
  -DOP8_BOOT_RESERVATION=1 -DOP8_QCDX_PRIVATE=1 -DOP8_BCM_STOCK_FILL=1 -DOP8_PERF_QUERY_STOCK=1 -DOP8_EXT_SOURCE_STOCK=1
  -DOP8_DAILY_NO_GATE=1 -DOP8_GMU_PREPARE=1 -DOP8_CPU_PPM=1 -DOP8_SLEEP_STATS=1 -DOP8_NATIVE_QCOM2519=1
  -DOP8_GRAPHICS_DEFAULTS=1"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
objs=
for s in $srcs; do
  o="$tmp/$(basename "$s" .c).obj"
  # shellcheck disable=SC2086 # $profile is a list of -D switches
  "$CLANG" --target=aarch64-pc-windows-msvc -O2 -ffreestanding -fms-compatibility -fms-extensions \
    -fstack-protector-strong $profile -Iinc -Igpu0-display -D_KERNEL_MODE -D_ARM64_=1 -DARM64 -DWINNT=1 \
    -DNTDDI_VERSION=0x0a000010 -D_WIN32_WINNT=0x0a00 -DKMDF_VERSION_MAJOR=1 \
    -DKMDF_VERSION_MINOR=15 -DKMDF_MINIMUM_VERSION_REQUIRED=15 -DPOOL_ZERO_DOWN_LEVEL_SUPPORT \
    -isystem "$inc/km" -isystem "$inc/shared" -isystem "$inc/km/crt" \
    -isystem "$WDK/Include/wdf/kmdf/1.15" \
    -I common \
    -Wall -Wno-invalid-token-paste -Wno-pragma-pack -Wno-ignored-attributes -Wno-microsoft-anon-tag \
    -Wno-ignored-pragma-intrinsic -Wno-nonportable-include-path -Wno-unknown-pragmas -Wno-multichar -Werror \
    -c "$s" -o "$o"
  objs="$objs $o"
done
echo "compiled:$(for o in $objs; do printf ' %s' "$(basename "$o")"; done)"
[ "${1:-}" = "--check" ] && exit 0

# Version resource (1.2.15.0).
"$LLVM_RC" /fo "$tmp/version.res" package/version.rc
"$LLVM_CVTRES" /machine:arm64 /timestamp:0 /out:"$tmp/version.obj" "$tmp/version.res"
objs="$objs $tmp/version.obj"

# Objects and libraries in byte order (LC_ALL=C), the order the daily binary was linked in; with /Brepro the output is
# then reproducible.
objs=$(for o in $objs; do echo "$o"; done | LC_ALL=C sort)
# shellcheck disable=SC2086 # $objs is a list of paths without spaces (mktemp)
"$LLD_LINK" /machine:arm64 /driver /subsystem:native,10.00 /osversion:10.0 \
  /version:1.0 /base:0x1c0000000 /fixed:no /entry:FxDriverEntry /nodefaultlib /dynamicbase /nxcompat \
  /guard:cf /tsaware:no /integritycheck /opt:ref /opt:icf /release /Brepro /out:op8pep.sys $objs \
  "$lib/BufferOverflowFastFailK.lib" "$wdflib/WdfDriverEntry.lib" "$wdflib/WdfLdr.lib" \
  "$lib/hal.lib" "$lib/ntoskrnl.lib"
shasum -a 256 op8pep.sys
