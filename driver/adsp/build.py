# SPDX-License-Identifier: MIT
"""Cross-compile the IN2010 ADSP backend using Clang, LLD and the ARM64 WDK."""
import argparse
from pathlib import Path
import struct
import subprocess

root = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--wdk", type=Path, required=True, help="Windows Kits/10 folder containing Include and Lib")
parser.add_argument("--version", default="10.0.26100.0")
parser.add_argument("--clang", default="clang")
parser.add_argument("--link", default="lld-link")
parser.add_argument("--out", type=Path, required=True)
args = parser.parse_args()
args.out.mkdir(parents=True, exist_ok=True)
headers = args.wdk / "Include" / args.version
libs = args.wdk / "Lib" / args.version / "km" / "arm64"
if not libs.is_dir():
    libs = libs.with_name("ARM64")
obj = args.out / "op8adsp.obj"
image = args.out / "op8adsp.sys"
subprocess.run([
    args.clang, "--target=aarch64-pc-windows-msvc", "-std=gnu17", "-ffreestanding",
    "-fms-compatibility", "-fms-extensions", "-D_KERNEL_MODE", "-D_ARM64_=1",
    "-DARM64", "-DWINNT=1", "-DNTDDI_VERSION=0x0a000010", "-D_WIN32_WINNT=0x0a00",
    "-Wno-invalid-token-paste", "-Wno-pragma-pack", "-Wno-ignored-attributes",
    "-Wno-microsoft-anon-tag", "-Wno-ignored-pragma-intrinsic", "-Wno-nonportable-include-path",
    "-Wno-pragma-system-header-outside-header", "-Wno-microsoft-enum-forward-reference",
    "-fstack-protector-strong", "-O2",
    *["-I" + str(headers / sub) for sub in ("km", "shared", "km/crt")],
    "-c", str(root / "op8adsp.c"), "-o", str(obj)
], check=True)
subprocess.run([
    args.link, "/machine:arm64", "/driver", "/subsystem:native,10.00",
    "/entry:GsDriverEntry", "/nodefaultlib", "/dynamicbase", "/nxcompat", "/integritycheck",
    "/out:" + str(image), str(obj),
    *[str(libs / name) for name in ("ntoskrnl.lib", "hal.lib", "libcntpr.lib", "bufferoverflowfastfailk.lib")]
], check=True)
b = image.read_bytes()
pe = struct.unpack_from("<I", b, 60)[0]
if b[pe:pe+4] != b"PE\0\0" or struct.unpack_from("<H", b, pe + 4)[0] != 0xaa64 or struct.unpack_from("<H", b, pe + 92)[0] != 1:
    raise ValueError("Expected ARM64 native-subsystem PE image")
print(f"Built {image} ({len(b)} bytes; ARM64 NATIVE)")
