#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Emit an ASL include for the IN2010 GPU0 single-panel ROM reader."""
import argparse
import hashlib
from pathlib import Path


def make_include(source: bytes, expected: str | None) -> tuple[str, str]:
    # Both plain text and a file already terminated by one NUL are accepted.
    text = source.removesuffix(b"\x00")
    if not text.strip() or b"\x00" in text:
        raise ValueError("expected nonempty UTF-8 panel text with no embedded NUL")
    if not text.decode("utf-8-sig").lstrip().startswith("<"):
        raise ValueError("expected an XML document or panel XML fragment")
    payload = text + b"\x00"
    digest = hashlib.sha256(payload).hexdigest()
    if expected is not None and digest != expected.lower():
        raise ValueError(f"panel payload SHA-256 mismatch (got {digest})")
    rows = [
        "    " + ", ".join(f"0x{b:02X}" for b in payload[i:i + 16])
        for i in range(0, len(payload), 16)
    ]
    payload_rows = ",\n".join(rows)
    source_asl = f"""// Generated from the supplied panel description. Payload SHA-256 {digest}
Name (PXML, Buffer (0x{len(payload):X}) {{
{payload_rows}
}})

// Qualcomm single-panel calling convention: Arg0 offset, Arg1 length,
// Arg2 panel selector (single built-in panel). The result is a Buffer.
Method (_ROM, 3, Serialized)
{{
    If (Arg1 == Zero) {{ Return (Buffer (Zero) {{}}) }}
    // The development reader uses a NUL sentinel for an out-of-range offset.
    If (Arg0 >= SizeOf (PXML)) {{ Return (Buffer (One) {{ 0 }}) }}
    Local0 = Arg1
    If (Local0 > 0x1000) {{ Local0 = 0x1000 }}
    Local1 = SizeOf (PXML) - Arg0
    If (Local0 > Local1) {{ Local0 = Local1 }}
    Return (Mid (PXML, Arg0, Local0))
}}
"""
    return source_asl, digest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="board owner's panel XML")
    parser.add_argument("output", type=Path, help="generated ASL include")
    parser.add_argument("--expect-sha256", help="expected hash including one terminal NUL")
    args = parser.parse_args()
    if args.input.resolve() == args.output.resolve():
        parser.error("choose an output separate from the input")
    try:
        asl, digest = make_include(args.input.read_bytes(), args.expect_sha256)
        args.output.write_text(asl, encoding="utf-8")
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")
    print(digest)


if __name__ == "__main__":
    main()
