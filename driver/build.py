#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the IN2010 drivers with clang and lld-link against the Windows 11 26100 WDK, and compare them with the builds that ran on the development phone.

  python3 driver/build.py --wdk "/path/to/Windows Kits/10"                 every driver -> driver/build/*.sys (unsigned)
  python3 driver/build.py --wdk "/path/to/Windows Kits/10" op8venus op8pil only these
  python3 driver/build.py --compare op8venus some/op8venus.sys             compare any build (signed or not) with the recorded one

The Windows Kits directory needs Include/10.0.26100.0/{km,shared}, Include/wdf/kmdf/{1.15,1.33}, Lib/10.0.26100.0/km/arm64 and
Lib/wdf/kmdf/arm64/{1.15,1.33}; op8dxv also needs Include/10.0.26100.0/um and Lib/10.0.26100.0/um/arm64. The WDK headers include each other with
inconsistent case, so use a case-insensitive file system (Windows, or macOS' default).

"same" means: identical to the recorded build, without the signature, the checksum and the link time. The recorded build is the file that ran on
the development phone: the daily file for op8dpp, op8gov, op8audio and Op8SmmuTrace, and for the others the build of this source that replaced the
daily file in a full check on the phone. That needs the same compiler (Apple clang 21.0.0) and linker (LLD 18.1.3; op8dxv: LLD 23.1.5, because
ARM64X needs a recent one). With other versions the code is equivalent but not identical. The results are unsigned: sign them with your own test
certificate."""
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

# ---- the drivers: sources, profile, extra switches, SHA-256 of the recorded build (normalised, see normal();
# None: not run on the phone in this form) ------------------------------------------------------------------------------
DRIVERS = {
    "op8adsp": (["adsp/op8adsp.c", "adsp/adsp.c", "adsp/smem.c", "adsp/aprlink.c",
                 "adsp/qrtr/channel.c", "adsp/qrtr/windows.c", "adsp/afe.c", "adsp/stream.c",
                 "adsp/amp.c", "adsp/guard.c", "adsp/ring.c", "adsp/mic.c",
                 "common/op8route.c", "common/op8wd.c", "qrtr/client.c", "qrtr/hk_qrtr_wire.c"],
        "dsp", ["-DOP8_QRTR_EDGE=QrAdsp"],
        "36f738c535e502e8ea0f79e0961c9c1b41b1d897b93fefe8c809e148efa7b7c7"),
    "op8slpi": (["slpi/op8slpi.c", "slpi/boot.c", "slpi/el2.c", "slpi/route.c",
        "slpi/glink.c", "slpi/service.c", "slpi/see-motion.c",
        "slpi/xnu/slpi_smem_ro.c", "slpi/xnu/slpi_oem130.c", "slpi/xnu/slpi_glink_core.c",
        "slpi/xnu/hk_fastrpc_wire.c", "slpi/xnu/slpi_apps_std.c", "slpi/xnu/slpi_std_scratch.c",
        "slpi/xnu/hk_see_light.c", "slpi/xnu/hk_registry_read.c", "slpi/xnu/hk_sensor_dependencies.c",
        "slpi/xnu/hk_vendor_attributes.c", "slpi/xnu/hk_wise_sample.c",
        "common/op8route.c", "common/op8wd.c", "qrtr/client.c"],
        "dsp", ["-DOP8_QRTR_EDGE=QrSlpi"],
        "7e731be9eecab8391aac0b5835a4fc70af9449558f11390c373b8c873c71c721"),
    "op8qrtr": (["qrtr/op8qrtr.c", "qrtr/directory.c", "qrtr/hk_qrtr_wire.c"],
        "dsp", [],
        "1e578ecb57b828a934a1f521052d44deb0c0aab1009687c4dc77db05b85e1e32"),
    "op8pil": (["pil/op8pil.c", "pil/venus_el2.c", "common/op8route.c", "common/op8wd.c"],
        "legacy", [],
        "419eca2cd1e55970488477102690e15af4dd1bc154a598b26bd0c981082f9df1"),
    "op8dpp": (["wlan-mac/op8dpp.c", "wlan-mac/persist_ext4.c"], "legacy", [],
        "bb0a3e2a936d17b2d636a089a437006d64ef66fe4d57b55529d313390e50cc35"),
    "op8usb": (["usb/op8usb.c"], "legacy", [],
        "5df665c2eecf168b647ea9c7e4da354e28a618fee47cf9d968fcffee6d41d18e"),
    "op8wd": (["watchdog/op8wd.c"], "legacy", [],
        "23bbb03a99d3dddde1d4ac574d91b86ebd7ff3e74820d56ef2444ac35f1f0999"),
    "op8gov": (["governor/op8gov.c"], "gov", [],
        "126fa58404dd0c0c3bde42c6fdb289df932e51b27d91b7ba2c937b45d78d6e86"),
    "op8venus": (["video/op8venus/op8venus.c", "video/op8venus/platform.c", "video/op8venus/session.c",
                  "video/op8venus/bufsize.c", "video/op8venus/hfi.c", "video/op8venus/hfi_pkt.c",
                  "video/op8venus/hfi_queue.c"], "venus", [],
        "df831975a55e33bdf82eef60fc5cc3e2075b23e8a0b75f7315707cbd13778629"),
    "op8dxv": (["video/op8dxv/op8dxv.c", "video/op8dxv/h264_head.c", "video/op8dxv/vp9_head.c",
                "video/op8dxv/defer.c", "video/op8dxv/fit.c"], "", [],
        "9ba3a8001b94e257e4e7f491dae772bfd2ede3bf2a0742b18a2becd49c14d6a8"),
    "op8sens": (["sensors/op8sens.c", "sensors/descriptor.c"], "vhf", [],
        "bab7ed1ca23f72d308a51c3fc78fbc5ab351d1b74a90fa402a0f668bfe20b35c"),
    "op8audio": (["windows-audio/op8audio.cpp"], "portcls", [],
        "bdf11018ba79b92581e69a4db3466a9336784478406dd836894fb1cf47f00ccc"),
    "Op8Bt": (["bluetooth/Op8Bt.c", "bluetooth/Handshake.c"], "kmdf2", [],
        "4857a4b5b001e90a5f0d2df20663c309c079eefaeae97cdabf759887ebc9fdc2"),
    "Sy771": (["input/touch/Sy771.c", "input/touch/report.c"], "kmdf2", [],
        "39d5131e0f9849baf3d1d9bbf268a8f61786231cac5ac3e81588fd47ccbbebaa"),
    "PonWake": (["input/power-key/PonWake.c"], "kmdf2", [],
        "7b4ccfd4c6c2aeb4a497ad3664d8202e6cf951d57bf53f2c9766e9c9905d7dd1"),
    "op8charge": (["charger/op8charge.c"], "kmdf", [],
        "b065c872b5ce1d67841e1bc84d05b880be382773a2afdd0540929eddb777d5b2"),
    "op8dpport": (["typec/op8dpnative.c", "typec/portbus.c", "typec/op8dpport.c"], "kmdf2", [],
        "c8ef910776427c7c79fb5ff5c4e8f4d3239e6a885ea1d980552db7657a73b8c7"),
    "Op8PepPass": (["filters/Op8PepPass.c"], "kmdf", [],
        "02b50fa4c0177e0121287c8f792f6d4479d44b4d3545e2e004b95ea4dcb86302"),
    "Op8SmmuTrace": (["filters/Op8SmmuTrace.c"], "legacy", [],
        "55b2c0bcdc63539c22a16e78f86c7e2e8cabb2fc758e6f4488c1156c9036e1bb"),
    "op8pd": (["typec/op8pd.c", "typec/spmi.c", "typec/pdphy.c", "typec/keeper.c", "typec/fsa.c", "typec/acpi.c"], "legacy", [],
        None),
}


def normal(data):
    """The image without its signature, checksum and link times (the tested files are signed)."""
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
    objects = []
    for source in DRIVERS["op8dxv"][0]:
        for k, t in target.items():
            obj = tmp / f"{Path(source).stem}-{k}.obj"
            run(o.clang, *t, *flags, "-c", ROOT / source, "-o", obj)
            objects.append(obj)
    if o.check:
        return None
    for k, t in target.items():
        run(o.clang, *t, "-c", src / "arm64x.S", "-o", tmp / f"arm64x-{k}.obj")
    run(o.lldx, "/lib", "/machine:arm64x", f"/def:{src}/rt.def", f"/defarm64native:{src}/rt.def", f"/out:{tmp}/rt.lib")
    um = folder(o.wdk, "Lib", VERSION, "um", "arm64")
    libs = [find(um, "kernel32.lib"), find(um, "advapi32.lib"), tmp / "rt.lib"]
    common = ["/nodefaultlib", "/opt:ref", "/dynamicbase", "/nxcompat", "/Brepro", "/release"]
    run(o.lldx, "/dll", "/machine:arm64x", *common, "/entry:DllMain", f"/out:{o.out}/op8dxv.dll",
        *objects, *[tmp / f"arm64x-{k}.obj" for k in target], *libs)
    return o.out / "op8dxv.dll"


def verdict(name, path):
    want, data = DRIVERS[name][3], path.read_bytes()
    same = hashlib.sha256(normal(data)).hexdigest() == want
    text = ("same as the recorded build" if same else "differs from the recorded build (other tool versions, or changed source)" if want
            else "built; not run on the phone in this form")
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
        print(f"{same} of {total} are the same as the recorded builds")
    return 0


if __name__ == "__main__":
    sys.exit(main())
