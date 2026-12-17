#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the IN2010 drivers with clang and lld-link against the Windows 11 26100 WDK, and compare them with the development phone's files.

  python3 driver/build.py --wdk "/path/to/Windows Kits/10"                 every driver -> driver/build/*.sys (unsigned)
  python3 driver/build.py --wdk "/path/to/Windows Kits/10" op8venus op8pil only these
  python3 driver/build.py --compare op8venus some/op8venus.sys             compare any build (signed or not) with the recorded one

The Windows Kits directory needs Include/10.0.26100.0/{km,shared}, Include/wdf/kmdf/{1.15,1.33}, Lib/10.0.26100.0/km/arm64 and
Lib/wdf/kmdf/arm64/{1.15,1.33}; op8dxv also needs Include/10.0.26100.0/um and Lib/10.0.26100.0/um/arm64. The WDK headers include each other with
inconsistent case, so use a case-insensitive file system (Windows, or macOS' default).

"same" means: identical to the file that runs on the development phone, without the signature, the checksum and the link time. That needs the same
compiler (Apple clang 21.0.0) and linker (LLD 18.1.3; op8dxv: LLD 23.1.5, because ARM64X needs a recent one). With other versions the code is
equivalent but not identical. The results are unsigned: sign them with your own test certificate."""
import argparse, hashlib, shutil, struct, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
VERSION = "10.0.26100.0"

# ---- compiler and linker switches -------------------------------------------------------------------------------------
CLANG = """-O2 -ffreestanding -fms-compatibility -fms-extensions -D_KERNEL_MODE -D_ARM64_=1 -DARM64 -DWINNT=1
  -DNTDDI_VERSION=0x0a000010 -D_WIN32_WINNT=0x0a00 -Wno-invalid-token-paste -Wno-pragma-pack -Wno-ignored-attributes
  -Wno-microsoft-anon-tag -Wno-ignored-pragma-intrinsic -Wno-nonportable-include-path -Wno-pragma-system-header-outside-header
  -Wno-sizeof-array-div -Wno-deprecated-declarations -Wno-microsoft-enum-forward-reference -Wno-visibility""".split()
LINK = """/machine:arm64 /subsystem:native,10.00 /osversion:10.0 /base:0x1c0000000 /fixed:no /nodefaultlib /dynamicbase /nxcompat
  /tsaware:no /integritycheck /release""".split()
SECTIONS = "/section:.text,ERP /section:.data,RWP /section:.rdata,RP /section:.pdata,RP /section:INIT,ERD".split()
ZERO_TIME, REPRO = ["/timestamp:0"], ["/Brepro"]
LEGACY = ["/driver", "/entry:DriverEntry"]
KMDF = ["/driver", "/entry:FxDriverEntry", "/version:1.0", "/guard:cf", "/opt:ref", "/opt:icf"]
NO_SP, SP = ["-fno-stack-protector"], ["-fstack-protector-strong"]
K115 = ["-DKMDF_VERSION_MAJOR=1", "-DKMDF_VERSION_MINOR=15", "-DKMDF_MINIMUM_VERSION_REQUIRED=15"]
K133 = ["-DKMDF_VERSION_MAJOR=1", "-DKMDF_VERSION_MINOR=33"]
ALL = ["bufferoverflowfastfailk", "cfg_support_v1", "hal", "libcntpr", "ntoskrnl", "vhfkm", "wdfdriverentry", "wdfldr", "wmilib"]

# profile: clang switches, KMDF version, linker switches, libraries in link order
PROFILES = {
    "dsp":     (NO_SP, None, LEGACY + SECTIONS + ZERO_TIME, ["ntoskrnl", "hal", "bufferoverflowfastfailk"]),
    "legacy":  (NO_SP, None, LEGACY + SECTIONS + ZERO_TIME, [n for n in ALL if not n.startswith("wdf")]),
    "gov":     (NO_SP + ["-fno-builtin", "-fdata-sections"], None, LEGACY + [SECTIONS[i] for i in (0, 2, 1, 3)] + ["/opt:ref"] + ZERO_TIME, ["ntoskrnl", "hal"]),
    "venus":   (SP, None, LEGACY + SECTIONS[:4] + ["/opt:ref"] + REPRO, ["ntoskrnl", "hal", "bufferoverflowfastfailk", "libcntpr"]),
    "portcls": (NO_SP + ["-std=c++17", "-fno-exceptions", "-fno-rtti"], None, ["/driver:wdm", "/entry:DriverEntry"] + SECTIONS + ZERO_TIME, ["portcls.def", "ntoskrnl", "hal", "libcntpr"]),
    "vhf":     (NO_SP + K133, "1.33", ["/driver", "/entry:FxDriverEntry"] + SECTIONS + ZERO_TIME, ["wdfdriverentry", "wdfldr", "vhfkm", "libcntpr", "ntoskrnl", "hal", "bufferoverflowfastfailk"]),
    "kmdf":    (SP + K115, "1.15", KMDF + REPRO, ["bufferoverflowfastfailk", "wdfdriverentry", "wdfldr", "hal", "ntoskrnl"]),
    "kmdf2":   (SP + K115, "1.15", KMDF + SECTIONS + ["/merge:.impcall=.rdata"] + REPRO, ALL),
}

# ---- the drivers: sources, profile, extra switches, SHA-256 of the phone's file (normalised, see normal();
# None: the phone has an older build) -----------------------------------------------------------------------------------
DRIVERS = {
    "op8adsp": (["adsp/op8adsp.c"], "dsp", ["-DOP8_QRTR_EDGE=QrAdsp"],
        "ea5f9eace85474579cd73b16e2385c02f55854d63f4080d6f91ecdedf6d680c7"),
    "op8slpi": (["slpi/op8slpi.c"], "dsp", ["-DOP8_QRTR_EDGE=QrSlpi"],
        "716bb152cd7721d146d2b0b0bd8fb64062bc1d4d2c25dccaed820d86e946469c"),
    "op8qrtr": (["qrtr/op8qrtr.c"], "dsp", [],
        "5d5512535b82d1334a6885746fe8c91dd66750e342bbf5efb7c8ae36e03a6c9c"),
    "op8pil": (["pil/op8pil.c"], "legacy", ["-DVENUS_DEADLINE_S=0u", "-DOP8PIL_VENUS_NATIVE=1", "-DOP8PIL_REARM=1"],
        "261e90ec6f089f0f64e6a75e68ad709e20c308b29cc6ea4fba0d7b11ee42dae6"),
    "op8dpp": (["wlan-mac/op8dpp.c", "wlan-mac/persist_ext4.c"], "legacy", [],
        "bb0a3e2a936d17b2d636a089a437006d64ef66fe4d57b55529d313390e50cc35"),
    "op8usb": (["usb/op8usb.c"], "legacy", [],
        "afa56c0aa07ebcf68f4e256573f15262b8765ae44556e1f5f49ab1131ccf0ab5"),
    "op8wd": (["watchdog/op8wd.c"], "legacy", [],
        "629a44e0f3c61bdfe8cdec1900a1224ddf327bb10f2ec5ce4a8ea8702777c360"),
    "op8gov": (["governor/op8gov.c"], "gov", [],
        "126fa58404dd0c0c3bde42c6fdb289df932e51b27d91b7ba2c937b45d78d6e86"),
    "op8venus": (["video/op8venus/op8venus.c", "video/op8venus/hfi_queue.c"], "venus", [],
        "6c30174f6dd84a2acc83f7429657f3dc626d90d0b2e3db44dbdbd06a70b6c5f7"),
    "op8dxv": (["video/op8dxv/op8dxv.c"], "", [],
        "3faddecac8dec29de867d65ad5c24277f875621eefcd784346467286bc5c093f"),
    "op8sens": (["sensors/op8sens.c"], "vhf", [],
        "7eeba6dc96d98aeaaa28d30c10455b94a0e5b0af7e74ffce92aa251cf6d0c113"),
    "op8audio": (["windows-audio/op8audio.cpp"], "portcls", [],
        "bdf11018ba79b92581e69a4db3466a9336784478406dd836894fb1cf47f00ccc"),
    "Op8Bt": (["bluetooth/Op8Bt.c"], "kmdf2", [],
        "caddf481d7c714823b4cb5a43574af7ce6834b74ae7ed7b3e65f3959cc624343"),
    "Sy771": (["input/touch/Sy771.c"], "kmdf2", [],
        "73140339466a18e2e17346b8b4783d6bb9dd6f58fa6e62c0a0541a4a1586603b"),
    "PonWake": (["input/power-key/PonWake.c"], "kmdf2", [],
        "26a51fe38ad9a7ee8e7735fdf75e52d405b86adaa132c512ff70ea1b735c5ffc"),
    "op8charge": (["charger/op8charge.c"], "kmdf", [],
        "ccd1a00f2106e29c1c6e14988e570107f779f1b71cca7730cdff8befa98b5969"),
    "op8dpport": (["typec/op8dpnative.c", "typec/op8dpport.c"], "kmdf2", [],
        "4511d066565d3dba29bc3ec3c4ca9dcce0887be5aa6497cd5b6b5b0ddd497b17"),
    "Op8PepPass": (["filters/Op8PepPass.c"], "kmdf", [],
        "44bef68fa519cd82bfb3423acb1082bc97ddd434df539fa4f3bff074a8b33b9b"),
    "Op8SmmuTrace": (["filters/Op8SmmuTrace.c"], "legacy", [],
        "55b2c0bcdc63539c22a16e78f86c7e2e8cabb2fc758e6f4488c1156c9036e1bb"),
    "op8pd": (["typec/op8pd.c"], "legacy", [],
        None),
}


def normal(data):
    """The image without its signature, checksum and link times (the phone's files are signed)."""
    b = bytearray(data)
    pe, = struct.unpack_from("<I", b, 60)
    struct.pack_into("<I", b, pe + 8, 0)                    # TimeDateStamp
    struct.pack_into("<I", b, pe + 88, 0)                   # CheckSum
    directories = pe + 24 + 112                             # PE32+
    cert, _ = struct.unpack_from("<II", b, directories + 32)
    struct.pack_into("<II", b, directories + 32, 0, 0)
    if cert:
        b = b[:cert]
    debug, size = struct.unpack_from("<II", b, directories + 48)
    count, = struct.unpack_from("<H", b, pe + 6)
    table = pe + 24 + struct.unpack_from("<H", b, pe + 20)[0]
    for i in range(count if debug else 0):
        va, raw_size, raw = struct.unpack_from("<III", b, table + 40 * i + 12)
        if va <= debug < va + raw_size:
            for k in range(size // 28):
                struct.pack_into("<I", b, raw + debug - va + 28 * k + 4, 0)
    return bytes(b).rstrip(b"\0")


def find(directory, name):
    """A file of the kit, whatever its case."""
    for p in directory.iterdir():
        if p.name.lower() == name.lower():
            return p
    raise SystemExit(f"not found: {directory / name}")


def folder(base, *parts):
    for part in parts:
        base = find(base, part)
    return base


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def build_driver(name, o, tmp):
    sources, profile, extra, _ = DRIVERS[name]
    cflags, kmdf, lflags, libs = PROFILES[profile]
    inc = o.wdk / "Include" / VERSION
    dirs = [inc / "km", inc / "shared", inc / "km/crt"] + ([o.wdk / "Include/wdf/kmdf" / kmdf] if kmdf else [])
    include = [x for d in dirs for x in ("-isystem", d)]
    objects = []
    for s in sources:
        obj = tmp / (Path(s).stem + ".obj")
        run(o.clang, "--target=aarch64-pc-windows-msvc", *CLANG, *cflags, *extra, *include, "-c", ROOT / s, "-o", obj)
        objects.append(obj)
    if o.check:
        return None
    km = folder(o.wdk, "Lib", VERSION, "km", "arm64")
    files = []
    for lib in libs:
        if lib.endswith(".def"):                            # an import library from the list of imports in this repository
            files.append(tmp / "portcls.lib")
            run(o.lld, "/lib", "/machine:arm64", f"/def:{ROOT / 'windows-audio' / lib}", f"/out:{files[-1]}")
        elif lib.startswith("wdf"):
            files.append(find(folder(o.wdk, "Lib", "wdf", "kmdf", "arm64", kmdf), lib + ".lib"))
        else:
            files.append(find(km, lib + ".lib"))
    out = o.out / f"{name}.sys"
    run(o.lld, *LINK, *lflags, f"/out:{out}", *objects, *files)
    return out


def build_dxv(o, tmp):
    """op8dxv.dll is ARM64X (an ARM64 and an ARM64EC half), because the Qualcomm driver it stands in front of is. No CRT."""
    src, inc = ROOT / "video/op8dxv", o.wdk / "Include" / VERSION
    target = {"a64": ["--target=aarch64-pc-windows-msvc", "-D_ARM64_=1"],
              "ec": ["--target=arm64ec-pc-windows-msvc", "-D_ARM64EC_=1", "-D_AMD64_=1"]}
    flags = """-O2 -ffreestanding -funwind-tables -fno-stack-protector -fms-compatibility -fms-extensions -fms-compatibility-version=19.40
      -DNTDDI_VERSION=0x0a000010 -D_WIN32_WINNT=0x0a00 -Wall -Wno-microsoft-anon-tag -Wno-ignored-pragma-intrinsic -Wno-unused-function
      -Wno-pragma-pack -Wno-nonportable-include-path""".split()
    flags += [x for d in ("um", "shared", "km/crt") for x in ("-isystem", inc / d)]
    parts = [("op8dxv.c", "op8dxv", [])]
    if o.tests:
        parts += [("op8dxv.c", "op8dxv-test", ["-DOP8DXV_TEST"]), ("op8dxv.c", "op8dxv-fake", ["-DOP8DXV_TEST", "-DOP8DXV_FAKE"]), ("dxvtest.c", "dxvtest", [])]
    for c, obj, extra in parts:
        for k, t in target.items():
            run(o.clang, *t, *flags, *extra, "-c", src / c, "-o", tmp / f"{obj}-{k}.obj")
    if o.check:
        return None
    for k, t in target.items():
        run(o.clang, *t, "-c", src / "arm64x.S", "-o", tmp / f"arm64x-{k}.obj")
    run(o.lldx, "/lib", "/machine:arm64x", f"/def:{src}/rt.def", f"/defarm64native:{src}/rt.def", f"/out:{tmp}/rt.lib")
    um = folder(o.wdk, "Lib", VERSION, "um", "arm64")
    libs = [find(um, "kernel32.lib"), find(um, "advapi32.lib"), tmp / "rt.lib"]
    common = ["/nodefaultlib", "/opt:ref", "/dynamicbase", "/nxcompat", "/Brepro", "/release"]
    for _, obj, _ in parts:
        if obj != "dxvtest":
            run(o.lldx, "/dll", "/machine:arm64x", *common, "/entry:DllMain", f"/out:{o.out / obj}.dll",
                *[tmp / f"{n}-{k}.obj" for n in (obj, "arm64x") for k in target], *libs)
        else:
            d3d = find(um, "d3d11.lib")
            run(o.lldx, "/machine:arm64", *common, "/subsystem:console", "/entry:Entry", f"/out:{o.out}/dxvtest.exe", tmp / "dxvtest-a64.obj", *libs, d3d)
            run(o.lldx, "/machine:arm64ec", *common, "/subsystem:console", "/entry:Entry", f"/out:{o.out}/dxvtest-x64.exe",
                tmp / "dxvtest-ec.obj", tmp / "arm64x-ec.obj", *libs, d3d)
    return o.out / "op8dxv.dll"


def verdict(name, path):
    want, data = DRIVERS[name][3], path.read_bytes()
    same = hashlib.sha256(normal(data)).hexdigest() == want
    text = ("same as on the phone" if same else "differs from the phone (other tool versions, or changed source)" if want
            else "built; the phone has an older build of this one")
    print(f"{name:14} {hashlib.sha256(data).hexdigest()[:16]}  {text}", flush=True)
    return same


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("names", nargs="*", help="drivers to build (default: all): " + ", ".join(DRIVERS))
    p.add_argument("--wdk", type=Path, help="the Windows Kits/10 directory")
    p.add_argument("--clang", default="clang")
    p.add_argument("--lld", default="lld-link", help="lld-link for the kernel drivers")
    p.add_argument("--lldx", help="lld-link with ARM64X support for op8dxv (default: --lld)")
    p.add_argument("--out", type=Path, default=ROOT / "build")
    p.add_argument("--check", action="store_true", help="compile only")
    p.add_argument("--tests", action="store_true", help="also build op8dxv's test DLLs and dxvtest.exe")
    p.add_argument("--compare", nargs=2, metavar=("NAME", "FILE"), help="compare a file with the recorded hash and stop")
    o = p.parse_args()
    if o.compare:
        return 0 if verdict(o.compare[0], Path(o.compare[1])) else 1
    if not o.wdk:
        p.error("--wdk is required")
    unknown = set(o.names) - set(DRIVERS)
    if unknown:
        p.error("unknown: " + ", ".join(sorted(unknown)))
    o.wdk, o.out, o.lldx = o.wdk.resolve(), o.out.resolve(), o.lldx or o.lld
    o.out.mkdir(parents=True, exist_ok=True)
    same = total = 0
    for name in o.names or DRIVERS:
        with tempfile.TemporaryDirectory() as t:
            out = build_dxv(o, Path(t)) if name == "op8dxv" else build_driver(name, o, Path(t))
        total += 1
        if out:
            same += verdict(name, out)
        else:
            print(f"{name:14} compiled", flush=True)
    if not o.check:
        print(f"{same} of {total} are the same as on the development phone")
    return 0


if __name__ == "__main__":
    sys.exit(main())
