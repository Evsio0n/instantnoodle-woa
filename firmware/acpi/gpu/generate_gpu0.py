#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Reconstruct the IN2010 development GPU0 SSDT using two owner-supplied inputs."""
import argparse
import hashlib
import re
import struct
import subprocess
import tempfile
from pathlib import Path

DSDT_SHA = "7f1fa976438265a7f1cfac7a896f157a48ede0d0a39eb81a89ef54f9a39262af"
PANEL_SHA = "4f0e93a8690fe96e5971575501d436a554b31378e04d17c001dd064de82f0b19"
TEMPLATE_SHA = "b6f1abd5c405736cc64061110b2788883601b5d2a244844dedce7840b0f92a44"

# RESI and _CRS use the same index. Size zero denotes a GIC system interrupt.
RESOURCES = [
    ("DISPLAY", "MDP_REGS", 0xae00000, 0x140000),
    ("DISPLAY", "DP_PHY_REGS", 0x88e0000, 0xf4000),
    ("DISPLAY", "VSYNC_INTERRUPT", 115, 0),
    ("GRAPHICS", "GFX_REGS", 0x3d00000, 0x3f010),
    ("GRAPHICS", "GFX_REG_CONT", 0x3d60000, 0x3f000),
    ("GRAPHICS", "GFX_INTERRUPT", 332, 0),
    ("GRAPHICS", "GPU_PDC_SEQ_MEM", 0xb290000, 0x10000),
    ("GRAPHICS", "GPU_PDC_REGS", 0xb490000, 0x10000),
    ("GRAPHICS", "GPU_CC", 0x3d90000, 0x9000),
    ("GRAPHICS", "GPU_RPMH_CPRF", 0xc200000, 0xffff),
    ("VIDEO", "VIDEO_REGS", 0xaa00000, 0x200000),
    ("VIDEO", "VIDC_INTERRUPT", 206, 0),
    ("VIDEO", "VIDC_WD_INTERRUPT", 207, 0),
    ("GRAPHICS", "GPU_RSCC", 0x3de0000, 0x10000),
]
SETTINGS = [
    ("ForceMaxPerf", 0), ("ForceStablePowerSettings", 0), ("ForceActive", 0),
    ("DeferForceActive", 0), ("PreventPowerCollapse", 0), ("DisableThermalMitigation", 0),
    ("DisableTzMDSSRestore", 1), ("UseLowPTForGfxPerProcess", 1),
    ("GPU64bAddrEnabled", 1), ("KeepUefiBuffer", 1),
]
PSTATES = [(587000000, 79, 256), (490000000, 59, 192), (400000000, 47, 128),
           (305000000, 35, 64), (0, 0, 0)]


def unique_replace(text, original, replacement):
    if text.count(original) != 1:
        raise ValueError("unexpected number of occurrences of " + original[:48])
    return text.replace(original, replacement)


def gpu_methods(donor):
    # Pin the entire input first. These anchors and the range below are scoped to GPU0.
    device = donor.split('        Device (GPU0)\n', 1)[1]
    engines = device[device.index("            Method (ENGS,"):device.index("            Method (TMDT,")]
    power = device[device.index("            Method (PMCL,"):device.index("            Method (_ROM,")]
    first = power.index("                Name (P004,")
    last = power.index("                Name (P005,", first)
    rows = [f'Package () {{"PSTATE",{i},{hz},{i},Package () {{"GPU",{attr}}},Package () {{{corner},0,0}}}}'
            for i, (hz, attr, corner) in enumerate(PSTATES)]
    group = ('Name (P004, Package () {"ENGINE_PSTATE_SET",2,"GRAPHICS_FREQ_CONTROL",'
             '"CORE_CLOCK",5,3,"TRUE",3,3,' + ',\n'.join(rows) + '})\n')
    power = power[:first] + group + power[last:]

    # Remove the engine package containing the VIDEO name. Keep display resources.
    engine = engines.rindex('"ENGINE",', 0, engines.index('"VIDEO"'))
    first = engines.rindex('Package (', 0, engine)
    opening = engines.index('{', first)
    depth = 1
    for pos in range(opening + 1, len(engines)):
        depth += (engines[pos] == '{') - (engines[pos] == '}')
        if not depth:
            break
    else:
        raise ValueError("unterminated VIDEO package")
    if engines[pos + 1] != ',':
        raise ValueError("unexpected VIDEO package delimiter")
    engines = engines[:first] + engines[pos + 2:]
    engines, count = re.subn(r'Package \(0x07\)(\s*\{\s*"ENGINES",\s*)0x05',
                             r'Package (0x06)\g<1>0x04', engines)
    if count != 1 or '"VIDEO"' in engines:
        raise ValueError("unexpected engine list")
    return power, engines


def build_asl(donor_bytes, panel_bytes):
    if hashlib.sha256(donor_bytes).hexdigest() != DSDT_SHA:
        raise ValueError("Kona reference DSL hash mismatch")
    payload = panel_bytes.removesuffix(b'\x00') + b'\x00'
    if hashlib.sha256(payload).hexdigest() != PANEL_SHA:
        raise ValueError("IN2010 panel profile hash mismatch (includes terminal NUL)")
    power, engines = gpu_methods(donor_bytes.decode("ascii"))
    resource_list = []
    for _, _, base, size in RESOURCES:
        if size:
            resource_list.append(f"Memory32Fixed (ReadWrite,{base:#x},{size:#x})")
        else:
            resource_list.append(f"Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) {{{base}}}")
    labels = [f'Package () {{"RESOURCE","{name}","{owner}"}}' for owner, name, _, _ in RESOURCES]
    settings = [f'Package () {{"{name}",{value}}}' for name, value in SETTINGS]
    # Historical _ROM implementation is kept here for exact AML comparison.
    # For a new interface with explicit zero-length semantics see drivers/display/qcdx.
    rom = """
Method (_ROM, 3, Serialized) {
    Name (PCFG, Buffer () { PAYLOAD })
    Local0 = Arg0
    Local1 = Arg1
    If (Local0 >= SizeOf (PCFG)) { Return (Buffer (One) { 0 }) }
    If (Local1 > 0x1000) { Local1 = 0x1000 }
    If ((Local0 + Local1) > SizeOf (PCFG)) { Local1 = SizeOf (PCFG) - Local0 }
    CreateField (PCFG, 8 * Local0, 8 * Local1, RBUF)
    Return (RBUF)
}
"""
    template = r"""
DefinitionBlock ("","SSDT",2,"OP8MU ","OP8GPU3D",1) {
    External (\_SB.SOID, IntObj)
    External (\_SB.SIDV, IntObj)
    External (\_SB.SIDT, IntObj)
    Scope (\_SB) {
        Device (GPU0) {
            Name (_HID,"QCOM253A")
            Name (_UID,0)
            Name (_HRV,0xCAFEF00D)
            Name (_CCA,1)
            Method (REGR,0,NotSerialized) { Return (Package () { SETTINGS }) }
            Name (_CRS, ResourceTemplate () { DESCRIPTORS })
            Method (RESI,0,NotSerialized) { Return (Package () {3,0,LABELS}) }
            Method (TMDT,0,NotSerialized) {
                Return (Package () {1,0,Package () {"THERMAL_DOMAINS",1,
                    Package () {"GPU","GPU0",Package () {"GRAPHICS","MDPBLT","ROTATOR"}}}})
            }
            POWER_METHOD
            ENGINE_METHOD
            PANEL_METHOD
        }
    }
}
"""
    panel_rows = [", ".join(f"0x{v:02X}" for v in payload[i:i+16]) for i in range(0, len(payload), 16)]
    for name, text in [("SETTINGS", ",".join(settings)), ("DESCRIPTORS", "\n".join(resource_list)),
                       ("LABELS", ",".join(labels)), ("PANEL_METHOD", rom.replace("PAYLOAD", ",\n".join(panel_rows))),
                       ("POWER_METHOD", power), ("ENGINE_METHOD", engines)]:
        template = unique_replace(template, name, text)
    return template


def runtime_table(table):
    if table[:4] != b'SSDT' or struct.unpack_from('<I', table, 4)[0] != len(table) or sum(table) & 255:
        raise ValueError("invalid compiled SSDT header or checksum")
    sentinel = b'\x08_HRV\x0c' + struct.pack('<I', 0xcafef00d)
    if table.count(sentinel) != 1:
        raise ValueError("expected one DWORD _HRV marker")
    result = bytearray(table)
    struct.pack_into('<I', result, result.index(sentinel) + 6, 0xd10)
    result[9] = 0
    result[9] = -sum(result) & 255
    return bytes(result)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--dsdt", type=Path, required=True)
    p.add_argument("--panel", type=Path, required=True)
    p.add_argument("--out", type=Path, required=True, help="new directory for private generated artifacts")
    p.add_argument("--iasl", default="iasl")
    args = p.parse_args()
    if args.out.exists():
        p.error("output directory must be new")
    asl = build_asl(args.dsdt.read_bytes(), args.panel.read_bytes())
    with tempfile.TemporaryDirectory() as staging:
        f = Path(staging, "GpuPnp.asl")
        f.write_text(asl)
        subprocess.run([args.iasl, str(f)], check=True)
        aml = f.with_suffix(".aml").read_bytes()
    sha = hashlib.sha256(aml).hexdigest()
    if sha != TEMPLATE_SHA:
        raise ValueError(f"compiled template mismatch: {sha} (check ACPICA release)")
    runtime = runtime_table(aml)
    args.out.mkdir(parents=True)
    (args.out / "GpuPnp.asl").write_text(asl)
    (args.out / "GpuPnp.aml").write_bytes(aml)
    (args.out / "GpuPnp-0d10.aml").write_bytes(runtime)
    print("template", sha)
    print("runtime", hashlib.sha256(runtime).hexdigest())


if __name__ == "__main__":
    main()
