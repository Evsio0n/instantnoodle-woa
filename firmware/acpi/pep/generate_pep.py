#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Generate the IN2010 combined PEP / dual-SMMU SSDT template offline."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from gpu_power import emit_methods, NAMES

REFERENCE = "7f1fa976438265a7f1cfac7a896f157a48ede0d0a39eb81a89ef54f9a39262af"
GOLD = "0b27eda3c71f31122640465e89b4305c1f8ee122d716764de4e452148740ebe0"
HERE = Path(__file__).resolve().parent

# IN2010 DT HLOS RPMh rails allowed in the board PEP resource description.
RAILS = set("""
smpa4 smpa5 smpa6 smpc8 smpf2 ldoa2 ldoa3 ldoa5 ldoa6 ldoa7 ldoa9 ldoa10
ldoa12 ldoa13 ldoa14 ldoa15 ldoa16 ldoa17 ldoa18 ldoc1 ldoc2 ldoc3 ldoc4
ldoc5 ldoc6 ldoc7 ldoc8 ldoc9 ldoc10 ldoc11 ldof2 ldof5 ldof6 bobc1
""".split())


def reference_object(source, kind, name):
    match = re.search(r"(?m)^ {12}" + kind + r" \(" + name + r",", source)
    if match is None:
        raise ValueError(f"missing PEP0.{name}")
    ending = r"\}\)" if kind == "Name" else r"\}"
    end = re.search(r"(?m)^ {12}" + ending, source[match.end():])
    if end is None:
        raise ValueError(f"unterminated PEP0.{name}")
    return source[match.start():match.end() + end.end()]


def replace_one(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"unexpected reference shape at {old!r}")
    return text.replace(old, new)


def rail_name(resource):
    m = re.fullmatch(r"PPP_RESOURCE_ID_(SMPS|LDO|BUCK_BOOST)(\d+)_([A-Z])", resource)
    if not m:
        return None
    prefix = {"SMPS": "smp", "LDO": "ldo", "BUCK_BOOST": "bob"}[m[1]]
    return prefix + m[3].lower() + m[2]


def generate(reference):
    # git checkouts on Windows may normalize line endings.
    raw = reference.read_bytes().replace(b"\r\n", b"\n")
    if hashlib.sha256(raw).hexdigest() != REFERENCE:
        raise ValueError("wrong reference DSDT; see README.md")
    source = raw.decode()
    pep = source[source.index("        Device (PEP0)"):]
    pep = pep[:re.search(r"(?m)^ {8}\}", pep).end()]
    crs = reference_object(pep, "Method", "_CRS")
    pattern = r"(Interrupt \(ResourceConsumer, )Edge(, ActiveHigh,[^\n]*\n\s*\{\s*0x00000265,)"
    crs, count = re.subn(pattern, r"\1Level\2", crs)
    if count != 1:
        raise ValueError("expected one board IRQ 0x265")
    ctpm = reference_object(pep, "Method", "CTPM")
    intr = reference_object(pep, "Method", "INTR")
    intr = replace_one(intr, "Return (RBUF)", "PMRK (16)\nReturn (RBUF)")
    marked = []
    for method, token in [(crs, 2), (ctpm, 4), (intr, 8)]:
        marked.append(method.replace("{", "{\nPMRK (%d)\n" % token, 1))
    resources = re.findall(r'"(PPP_RESOURCE_ID_[A-Z0-9_]+)"', reference_object(pep, "Name", "PPPP"))
    kept = [v for v in resources if rail_name(v) in RAILS]
    if len(kept) != 34 or {rail_name(v) for v in kept} != RAILS:
        raise ValueError("Kona resource inventory differs")
    pp = ",\n".join('Package (1) {"' + v + '"}' for v in kept)
    ranges = reference_object(pep, "Name", "PRRP")
    methods = emit_methods()
    stnd = ", ".join('"' + name[::-1] + '"' for name in NAMES)
    mmus = "\n".join((HERE.parent / "smmu" / (name + ".aslinc")).read_text() for name in ("MMU0", "MMU1"))
    template = (HERE / "PepSmmu.aslt").read_text()
    for key, value in {"REFERENCE_METHODS": "\n".join(marked), "RAILS": pp, "RANGES": ranges,
                       "COMPONENT_NAMES": stnd, "COMPONENT_METHODS": methods, "SMMU_DEVICES": mmus}.items():
        template = replace_one(template, "@" + key + "@", value)
    return template


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("reference", type=Path)
    p.add_argument("build_dir", type=Path)
    p.add_argument("--iasl", default="iasl")
    p.add_argument("--source-only", action="store_true")
    args = p.parse_args()
    source = generate(args.reference)
    args.build_dir.mkdir(parents=True, exist_ok=False)
    (args.build_dir / "PepSmmu.asl").write_text(source)
    if args.source_only:
        return
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp, "PepSmmu.asl")
        path.write_text(source)
        subprocess.run([args.iasl, str(path)], check=True)
        table = path.with_suffix(".aml").read_bytes()
    if hashlib.sha256(table).hexdigest() != GOLD or sum(table) % 256:
        raise ValueError("AML differs from the verified pre-publication template; use iASL 20230628")
    (args.build_dir / "PepSmmu.template.aml").write_bytes(table)
    print(f"Verified {len(table)} bytes, sha256 {GOLD}")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
