#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the IN2010 drivers with clang and lld-link against the Windows 11 26100 WDK, and compare them with the builds that ran on the development phone.

  python3 tools/build.py --wdk "/path/to/Windows Kits/10"                 baseline drivers -> build/ (unsigned)
  python3 tools/build.py --in2010 --wdk "$WDK" --pcw "$PCW"             matched profile -> build/in2010/
  python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8venus op8pil only these
  python3 tools/build.py --compare op8venus some/op8venus.sys             compare any build (signed or not) with the recorded one

The Windows Kits directory needs Include/10.0.26100.0/{km,shared}, Include/wdf/kmdf/{1.15,1.33}, Lib/10.0.26100.0/km/arm64 and
Lib/wdf/kmdf/arm64/{1.15,1.33}; op8dxv also needs Include/10.0.26100.0/um and Lib/10.0.26100.0/um/arm64. The WDK headers include each other with
inconsistent case, so use a case-insensitive file system (Windows, or macOS' default).

"same" means: identical to the recorded build, without the signature, the checksum and the link time. The recorded build is the file that ran on
the development phone: the daily file for Op8SmmuTrace, and for the others the build of this source that replaced the daily file in a
full check on the phone. That needs the same compiler (Apple clang 21.0.0) and linker (LLD 18.1.3; op8dxv: LLD 23.1.5, because
ARM64X needs a recent one). With other versions the code is equivalent but not identical. The results are unsigned: sign them with your own test
certificate."""
import argparse, hashlib, os, shutil, struct, subprocess, sys, tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
ROOT = REPO / "drivers"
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
    "kmdfhid": (SP + K115, "1.15", ["/driver", "/entry:FxDriverEntry", "/version:1.0"] + SECTIONS + ["/opt:ref"] + REPRO, ["bufferoverflowfastfailk", "hal", "libcntpr", "ntoskrnl", "vhfkm", "wdfdriverentry", "wdfldr"]),
    "mbb":     (SP + K115 + ["-mno-incremental-linker-compatible", "-DNT_PROCESSOR_GROUPS=1"], "1.15", KMDF + SECTIONS + ["/merge:.impcall=.rdata"] + REPRO, ["bufferoverflowfastfailk", "hal", "ntoskrnl", "wdfdriverentry", "wdfldr"]),
    "port":    (NO_SP, None, LEGACY + SECTIONS[:4] + ["/opt:ref"] + REPRO, ["hal", "ntoskrnl"]),
}

# ---- the drivers: sources, profile, extra switches, SHA-256 of the recorded build (normalised, see normal();
# None: not run on the phone in this form) ------------------------------------------------------------------------------
DRIVERS = {
    "op8adsp": (["audio/op8adsp/src/op8adsp.c", "audio/op8adsp/src/adsp.c", "audio/op8adsp/src/smem.c", "audio/op8adsp/src/aprlink.c",
                 "audio/op8adsp/src/core/qrtr_channel.c", "audio/op8adsp/src/qrtr.c", "audio/op8adsp/src/afe.c", "audio/op8adsp/src/stream.c",
                 "audio/op8adsp/src/amp.c", "audio/op8adsp/src/guard.c", "audio/op8adsp/src/ring.c", "audio/op8adsp/src/mic.c", "audio/op8adsp/src/sat.c", "audio/op8adsp/src/voice.c",
                 "common/route.c", "common/watchdog.c", "common/qrtr_client.c", "common/qrtr_wire.c"],
        "dsp", ["-DOP8_QRTR_EDGE=QrAdsp"],
        None),
    "op8slpi": (["sensors/op8slpi/src/op8slpi.c", "sensors/op8slpi/src/boot.c", "sensors/op8slpi/src/el2.c", "sensors/op8slpi/src/route.c",
        "sensors/op8slpi/src/glink.c", "sensors/op8slpi/src/service.c", "sensors/op8slpi/src/core/see_motion.c",
        "sensors/op8slpi/src/core/smem_ro.c", "sensors/op8slpi/src/core/oem130.c", "sensors/op8slpi/src/core/glink_core.c",
        "sensors/op8slpi/src/core/fastrpc_wire.c", "sensors/op8slpi/src/core/apps_std.c", "sensors/op8slpi/src/core/std_scratch.c",
        "sensors/op8slpi/src/core/see_light.c", "sensors/op8slpi/src/core/registry_read.c", "sensors/op8slpi/src/core/sensor_dependencies.c",
        "sensors/op8slpi/src/core/vendor_attributes.c", "sensors/op8slpi/src/core/wise_sample.c",
        "common/route.c", "common/watchdog.c", "common/qrtr_client.c"],
        "dsp", ["-DOP8_QRTR_EDGE=QrSlpi"],
        "4284174aec0d07f0470ebd390d2bb260a4959d081e63a0e656ad140b79e31790"),
    "op8qrtr": (["platform/op8qrtr/src/op8qrtr.c", "platform/op8qrtr/src/core/directory.c", "common/qrtr_wire.c"],
        "dsp", [],
        "32f60ee2f56eccc4930610bd732c266a3b4ba42d68a8d52347feea69995c4e29"),
    "op8pil": (["platform/op8pil/src/op8pil.c", "platform/op8pil/src/venus_el2.c", "common/route.c", "common/watchdog.c"],
        "legacy", [],
        "4c6abe59ce93bfb405501e862204a83eb68beec7b03f22215374c04a607c0132"),
    "op8dpp": (["wireless/op8dpp/src/op8dpp.c", "wireless/op8dpp/src/core/persist_ext4.c"], "legacy", [],
        "36d1fb79bda2f880f064aec19c5da45423eaab72201b8bee3d93be521baa228c"),
    "op8usb": (["platform/op8usb/src/op8usb.c"], "legacy", [],
        "7004bfbe67db12caffad0f207e26fb60e2892ec519e8ef450b36334f41e80e95"),
    "op8wd": (["platform/op8wd/src/op8wd.c"], "legacy", [],
        "81a53900e878b5ab43059ef43c75641d9d09d4a42fc599e465bbc2a45c9c30e2"),
    "op8gov": (["power/op8gov/src/op8gov.c"], "gov", [],
        "2c26d1cf9af2ba76a4afcf24e02a6fa9004b399632cded1115df632358389bd7"),
    "op8venus": (["video/op8venus/src/op8venus.c", "video/op8venus/src/platform.c", "video/op8venus/src/session.c",
                  "video/op8venus/src/core/bufsize.c", "video/op8venus/src/hfi.c", "video/op8venus/src/core/hfi_pkt.c",
                  "video/op8venus/src/core/hfi_queue.c"], "venus", [],
        None),
    "op8dxv": (["video/op8dxv/src/op8dxv.c", "video/op8dxv/src/core/h264_head.c", "video/op8dxv/src/core/hevc_head.c", "video/op8dxv/src/core/vp9_head.c",
                "video/op8dxv/src/core/defer.c", "video/op8dxv/src/core/fit.c"], "", [],
        None),
    "op8sens": (["sensors/op8sens/src/op8sens.c", "sensors/op8sens/src/descriptor.c"], "vhf", [],
        None),
    "op8audio": (["audio/op8audio/src/op8audio.cpp"], "portcls", [],
        "56e7cc2049699729787f73711d574f41af8dc2026fc4ca37e9b9275c20575e25"),
    "Op8Bt": (["wireless/op8bt/src/op8_bt.c", "wireless/op8bt/src/handshake.c"], "kmdf2", [],
        "4857a4b5b001e90a5f0d2df20663c309c079eefaeae97cdabf759887ebc9fdc2"),
    "Sy771": (["input/sy771/src/sy771.c", "input/sy771/src/report.c"], "kmdf2", [],
        "39d5131e0f9849baf3d1d9bbf268a8f61786231cac5ac3e81588fd47ccbbebaa"),
    "PonWake": (["input/ponwake/src/ponwake.c", "input/ponwake/src/volbus.c", "input/ponwake/src/volhid.c"], "kmdfhid", [],
        # the phone's file is the same code; it differs in the source line numbers handed to the framework (__LINE__)
        "1bb0983dc9a5d4d7644c5a65b0b4d736df393d79864ada6e2135f077e4cecb56"),
    "op8dp": (["display/op8dp/src/core/dp_aux.c", "display/op8dp/src/core/dp_panel.c", "display/op8dp/src/core/dp_phy.c", "display/op8dp/src/fsa.c",
               "display/op8dp/src/keeper.c", "display/op8dp/src/op8dp.c", "display/op8dp/src/pd.c", "display/op8dp/src/pmic.c"], "port", [],
        "6fa9809bb0a0e59513bb6054fee2bf40f680c400cd8bbe4186c2a949dc2cae2c"),
    "op8mdm": (["modem/op8mdm/src/windows/net.c", "modem/op8mdm/src/windows/mbb.c"]   # first, in this order: MbbCx builds on NetAdapterCx
        + [f"modem/op8mdm/src/core/{n}.c" for n in """cell cycle data dcm diag fat heat link loc mbim qrtr run sahara sat sim tftp util
           mhi_host""".split()]
        + [f"modem/op8mdm/src/windows/{n}.c" for n in ("gnss", "op8mdm", "other", "wlan")], "mbb", [],
        None),
    "op8charge": (["power/op8charge/src/op8charge.c"], "kmdf", [],
        "b065c872b5ce1d67841e1bc84d05b880be382773a2afdd0540929eddb777d5b2"),
    "op8dpport": (["display/op8dpport/src/op8dpnative.c", "display/op8dpport/src/portbus.c", "display/op8dpport/src/op8dpport.c"], "kmdf2", [],
        "c8ef910776427c7c79fb5ff5c4e8f4d3239e6a885ea1d980552db7657a73b8c7"),
    "Op8PepPass": (["platform/op8peppass/src/op8peppass.c"], "kmdf", [],
        "02b50fa4c0177e0121287c8f792f6d4479d44b4d3545e2e004b95ea4dcb86302"),
    "Op8SmmuTrace": (["platform/op8smmutrace/src/op8smmutrace.c"], "legacy", [],
        "55b2c0bcdc63539c22a16e78f86c7e2e8cabb2fc758e6f4488c1156c9036e1bb"),
    "op8pd": (["../experimental/op8pd/src/op8pd.c", "../experimental/op8pd/src/spmi.c", "../experimental/op8pd/src/pdphy.c", "../experimental/op8pd/src/keeper.c", "../experimental/op8pd/src/fsa.c", "../experimental/op8pd/src/acpi.c"], "legacy", [],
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
    if name == "op8venus" and o.in2010:
        dirs = REPO / "profiles/kona"
        extra = [*extra, "-DOP8_VP9_TIMELINE=1", "-DOP8_VP9_BATCH=1",
                 "-DOP8_VCM_RATE_V2=1", f"-I{dirs / 'common'}", f"-I{dirs / 'op8venus'}",
                 "-DOP8_VENUS_PLANE_COPY=1", "-DOP8_VENUS_PCW=1", f"-I{o.pcw}"]
    inc = o.wdk / "Include" / VERSION
    dirs = [inc / "km", inc / "shared", inc / "km/crt"] + ([o.wdk / "Include/wdf/kmdf" / kmdf] if kmdf else [])
    if profile == "mbb":
        dirs += [inc / "km/netcx/kmdf/adapter/2.1", inc / "shared/netcx/shared/1.0", inc / "km/mbbcx/1.0"]
    include = [x for d in dirs for x in ("-isystem", d)]
    extra = [f"-I{ROOT / x[2:]}" if x.startswith("-I") else x for x in extra]
    objects, home = [], next((ROOT / s.split("/src/")[0] for s in sources if "/src/" in s))
    extra = [f"-I{home / 'src'}", f"-I{ROOT}", *extra]
    for s in sources:
        obj = tmp / (s.replace("/", "-").replace("..", "") + ".obj")
        # WDF puts __FILE__ into the driver: only the file's name, not where it was compiled
        headers = [] if "/op8mdm/src/core/" in s else include         # the modem's portable part knows no Windows header
        run(o.clang, "--target=aarch64-pc-windows-msvc", *CLANG, *cflags, *extra, *headers, f"-fmacro-prefix-map={(ROOT / s).parent}/=",
            "-c", ROOT / s, "-o", obj)
        objects.append(obj)
    if o.check:
        return None
    km = folder(o.wdk, "Lib", VERSION, "km", "arm64")
    files = []
    for lib in libs:
        if lib.endswith(".def"):                            # an import library from the list of imports in this repository
            files.append(tmp / "portcls.lib")
            run(o.lld, "/lib", "/machine:arm64", f"/def:{ROOT / 'audio/op8audio/src' / lib}", f"/out:{files[-1]}")
        elif lib.startswith("wdf"):
            files.append(find(folder(o.wdk, "Lib", "wdf", "kmdf", "arm64", kmdf), lib + ".lib"))
        else:
            files.append(find(km, lib + ".lib"))
    if name == "op8venus" and o.in2010:
        objects.append(o.pcw / "op8pcw.res")
    out = o.out / f"{name}.sys"
    run(o.lld, *LINK, *lflags, f"/out:{out}", *objects, *files)
    return out


def build_dxv(o, tmp):
    """op8dxv.dll is ARM64X (an ARM64 and an ARM64EC half), because the Qualcomm driver it stands in front of is. No CRT."""
    kit = o.um_wdk or o.wdk
    src, inc = ROOT / "video/op8dxv/src", kit / "Include" / VERSION
    target = {"a64": ["--target=aarch64-pc-windows-msvc", "-D_ARM64_=1"],
              "ec": ["--target=arm64ec-pc-windows-msvc", "-D_ARM64EC_=1", "-D_AMD64_=1"]}
    flags = """-O2 -ffreestanding -funwind-tables -fno-stack-protector -fms-compatibility -fms-extensions -fms-compatibility-version=19.40
      -DNTDDI_VERSION=0x0a000010 -D_WIN32_WINNT=0x0a00 -Wall -Wno-microsoft-anon-tag -Wno-ignored-pragma-intrinsic -Wno-unused-function
      -Wno-pragma-pack -Wno-nonportable-include-path""".split()
    flags += [x for d in ("um", "shared", "km/crt") for x in ("-isystem", inc / d)] + [f"-I{src}", f"-I{ROOT}"]
    if o.in2010:
        flags += ["-DOP8_DXV_UHD_PIPELINE=1", "-DOP8_VP9_TIMELINE=1", "-DOP8_DXV_VP9_PAIR=1",
                  "-DOP8_VP9_BATCH=1", "-DOP8_DXV_SCOPED_PRESENT=1", "-DOP8_DXV_DEFER_VISIBLE=1",
                  "-DOP8_DXV_DRAW_USE=1"]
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
    um = folder(kit, "Lib", VERSION, "um", "arm64")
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


# SHA-256 of unsigned artifacts, including the resource revision and linker stamp.
IN2010 = {
    "op8pep": "f80d5fd7d96f8697b8bfd51fb6b48bf406eef79d10525f3f16bc87bcea272020",
    "op8venus": "05a5509fb90dbc6aefc0a6c6cb57b765fd45bbc82ddf02f8f907cdf00e4d0be9",
    "op8dxv": "53558abc8c8ac0d7bea36ec82aa166ee872db4d296f5deed04975c3e2c2ae95d",
    "op8kgpio": "dae8696f80da759b7de6a8895080414c9d3cb02ebed1c1801d1ebe5fd62490a1",
}


def build_in2010(o, names):
    if "op8venus" in names:
        if o.pcw is None:
            raise ValueError("Generate op8pcw.h and op8pcw.res first. See profiles/kona/README.md")
        o.pcw = o.pcw.resolve()
        for filename in ("op8pcw.h", "op8pcw.res"):
            if not (o.pcw / filename).is_file():
                raise FileNotFoundError(o.pcw / filename)
    env = dict(os.environ, WDK=str(o.wdk), CLANG=o.clang, LLD_LINK=o.lld)
    mismatch = []
    for name in names:
        if name == "op8pep":
            out = o.out / "op8pep.sys"
            subprocess.run(["sh", str(REPO / "profiles/kona/op8pep/build.sh")], check=True,
                           env=dict(env, OP8_PEP_OUTPUT=str(out)))
            shutil.copyfile(REPO / "profiles/kona/op8pep/package/op8pep.inf", o.out / "op8pep.inf")
        elif name == "op8kgpio":
            subprocess.run(["sh", str(ROOT / "input/op8kgpio/build.sh"), str(o.out)], check=True, env=env)
            out = o.out / "op8kgpio.sys"
        else:
            with tempfile.TemporaryDirectory() as tmp:
                out = build_dxv(o, Path(tmp)) if name == "op8dxv" else build_driver(name, o, Path(tmp))
        digest = hashlib.sha256(out.read_bytes()).hexdigest()
        if digest != IN2010[name]:
            mismatch.append(name)
        print(f"{name:14} {digest}  " + ("different build" if name in mismatch else "reference match"))
    if mismatch:
        print("Check input resources and tool versions for " + ", ".join(mismatch), file=sys.stderr)
    return int(bool(mismatch) and o.strict)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("names", nargs="*", help="drivers to build (default: all): " + ", ".join(DRIVERS))
    p.add_argument("--wdk", type=Path, help="the Windows Kits/10 directory")
    p.add_argument("--clang", default="clang")
    p.add_argument("--lld", default="lld-link", help="lld-link for the kernel drivers")
    p.add_argument("--lldx", help="lld-link with ARM64X support for op8dxv (default: --lld)")
    p.add_argument("--out", type=Path, default=REPO / "build")
    p.add_argument("--check", action="store_true", help="compile only")
    p.add_argument("--compare", nargs=2, metavar=("NAME", "FILE"), help="compare a file with the recorded hash and stop")
    p.add_argument("--in2010", action="store_true", help="build the matched Kona profile (see profiles/kona)")
    p.add_argument("--pcw", type=Path, help="directory containing the generated Venus counter header and resource")
    p.add_argument("--um-wdk", type=Path, help="optional separate SDK root for ARM64X headers and libraries")
    p.add_argument("--strict", action="store_true", help="fail if any IN2010 output differs from the reference")
    o = p.parse_args()
    if o.in2010 and (o.compare or o.check):
        p.error("--in2010 performs a complete build and compares unsigned outputs")
    if not o.in2010 and (o.pcw or o.strict):
        p.error("--pcw and --strict require --in2010")
    if o.compare:
        return 0 if verdict(o.compare[0], Path(o.compare[1])) else 1
    if not o.wdk:
        p.error("--wdk is required")
    unknown = set(o.names) - set(IN2010 if o.in2010 else DRIVERS)
    if unknown:
        p.error("unknown: " + ", ".join(sorted(unknown)))
    o.wdk, o.out, o.lldx = o.wdk.resolve(), o.out.resolve(), o.lldx or o.lld
    if o.in2010 and o.out == REPO / "build":
        o.out /= "in2010"
    o.out.mkdir(parents=True, exist_ok=True)
    if o.in2010:
        return build_in2010(o, o.names or list(IN2010))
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
