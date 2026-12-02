"""Compile the IN2010 SSDT and generate PowerTable.h for BoardBattery.c."""
import argparse
from pathlib import Path
import struct
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--iasl", default="iasl")
    parser.add_argument("--output", type=Path, default=Path(__file__).with_name("PowerTable.h"))
    args = parser.parse_args()
    source = Path(__file__).resolve().with_name("BoardPower.asl")
    with tempfile.TemporaryDirectory() as tmp:
        prefix = Path(tmp, "BoardPower")
        subprocess.run([args.iasl, "-p", str(prefix), str(source)], check=True)
        aml = prefix.with_suffix(".aml").read_bytes()
    if aml[:4] != b"SSDT" or struct.unpack_from("<I", aml, 4)[0] != len(aml) or sum(aml) % 256:
        raise ValueError("invalid SSDT header or checksum")
    for sentinel in [*range(0xBAD10001, 0xBAD10009), 0xBAF00180, 0xBAF00280]:
        if aml.count(b"\x0c" + struct.pack("<I", sentinel)) != 1:
            raise ValueError(f"expected exactly one AML DWORD {sentinel:#x}")
    rows = [", ".join(f"0x{byte:02x}" for byte in aml[i:i + 16]) for i in range(0, len(aml), 16)]
    args.output.write_text("static const UINT8 powerTable[] = {\n  " + ",\n  ".join(rows) + "\n};\n")


if __name__ == "__main__":
    main()
