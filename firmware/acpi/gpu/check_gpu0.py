#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check the rebuilt runtime GPU0 table with ACPICA; no device access."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile

RUNTIME_SHA = "3f5f519515b506a0c2fe29065eb4d3894f7705d160c3567ba8c33378d712b19e"

# Model the three board selectors supplied by the platform DSDT.
FIXTURE = r'''
DefinitionBlock ("","SSDT",2,"OP8MU ","GPUEVAL ",1)
{
    External (\_SB.GPU0.PMCL, MethodObj)
    External (\_SB.GPU0.ENGS, MethodObj)
    External (\_SB.GPU0._ROM, MethodObj, BuffObj, {IntObj,IntObj,IntObj})
    Scope (\_SB) {
        Name (SOID, 0x164)
        Name (SIDV, 0x20001)
        Name (SIDT, 0)
    }
    Method (ECNT,0,Serialized) {
        Local0 = \_SB.GPU0.ENGS ()
        Local1 = DerefOf (Local0[3])
        Return (DerefOf (Local1[1]))
    }
    Method (PSET,0,Serialized) {
        Local0 = \_SB.GPU0.PMCL ()
        Local1 = DerefOf (Local0[4])
        Local2 = DerefOf (Local1[0x0C])
        Local3 = DerefOf (Local1[0x0D])
        Local4 = Package (5) {}
        Local4[0] = SizeOf (Local0)
        Local4[1] = DerefOf (Local0[2])
        Local4[2] = DerefOf (Local2[4])
        Local4[3] = DerefOf (Local3[4])
        Local4[4] = SizeOf (Local2)
        Return (Local4)
    }
    Method (RROW,1,Serialized) {
        Local0 = \_SB.GPU0.PMCL ()
        Local1 = DerefOf (Local0[4])
        Local2 = DerefOf (Local1[0x0C])
        Local3 = DerefOf (Local2[Arg0 + 9])
        Local4 = DerefOf (Local3[5])
        Return (Local4)
    }
    Method (RLEN,2,Serialized) {
        Return (SizeOf (\_SB.GPU0._ROM (Arg0, Arg1, 0)))
    }
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runtime_aml", type=Path)
    options = parser.parse_args()
    aml = options.runtime_aml.resolve()
    actual = aml.read_bytes()
    if hashlib.sha256(actual).hexdigest() != RUNTIME_SHA or sum(actual) & 255:
        parser.exit(1, "runtime AML hash/checksum mismatch\n")
    cases = [(r"\_SB.GPU0._HRV", [0xd10]), ("ECNT", [4]), ("PSET", [15, 12, 5, 11, 14])]
    for i, corner in enumerate([256, 192, 128, 64, 0]):
        cases.append((f"RROW {i}", [corner, 0, 0]))
    cases.extend([("RLEN 0 0x2000", [4096]), ("RLEN 0xffffffff 0x10", [1])])
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp, "fixture.asl")
        path.write_text(FIXTURE)
        subprocess.run(["iasl", str(path)], check=True)
        command = "; ".join("evaluate " + method for method, _ in cases)
        run = subprocess.run(["acpiexec", "-b", command, str(aml), str(path.with_suffix(".aml"))],
                             check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    results = run.stdout.split("Evaluating ")[1:]
    if len(results) != len(cases):
        raise ValueError("missing ACPI evaluations:\n" + run.stdout)
    for result, (method, expected) in zip(results, cases):
        got = [int(n, 16) for n in re.findall(r"\[Integer\] = ([0-9A-Fa-f]+)", result)]
        if got != expected:
            raise ValueError(f"{method}: expected {expected}, got {got}\n{result}")
    print(f"Verified runtime AML, checksum and {len(cases)} board-profile evaluations.")


if __name__ == "__main__":
    main()
