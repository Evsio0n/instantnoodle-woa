"""Verify or apply the four IN2010 MDSS display edits to a known ARM64 PE.

With --output, create an unsigned local build artifact. Input is never edited.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys


# Exact input SHA-256 -> expected SHA-256 of the patched raw .text section.
BASES = {
    "ff4846e4533708e4efd3a18971eefcd2ea438b10d31f266d569c65d9eae70ed5":
        "836443c7a31d3d4745e65844a2ea00a9bd1dd51f5f57bfa70ca338d68ff53f78",
    "d08cd5fa5edbd1e9821d784b84fcbf647e8656580f451f2170059cbf81a7c32f":
        "746c74d594f5bfd855d24d33d661489e1820e629771573c3eaca0edeb79e8d24",
}

# RVA, original ARM64 word, replacement ARM64 word, display function.
EDITS = (
    (0xAD590, 0x54000061, 0xD503201F, "MDSS reinitialization: use the UBWC4 setup path"),
    (0xC9268, 0x54000061, 0xD503201F, "MDSS initialization: use the same setup path"),
    (0xC9DDC, 0x2A080189, 0x528207C9, "program UBWC_STATIC = 0x103e"),
    (0xC9DFC, 0x52800029, 0x52800049, "program UBWC_CTRL_2 = 2"),
)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def pe_checksum(data):
    # The checksum field must be zero before this calculation.
    total = 0
    for (word,) in struct.iter_unpack("<H", data):
        total += word
        total = (total & 0xffff) + (total >> 16)
    return ((total & 0xffff) + (total >> 16)) + len(data)


def prepare(data):
    expected = BASES.get(digest(data))
    if expected is None:
        raise ValueError("unrecognized input SHA-256; see the two supported baselines")
    pe, = struct.unpack_from("<I", data, 0x3c)
    machine, sections = struct.unpack_from("<HH", data, pe + 4)
    opt = pe + 24
    opt_size, = struct.unpack_from("<H", data, pe + 20)
    if data[pe:pe+4] != b"PE\0\0" or machine != 0xaa64 or struct.unpack_from("<H", data, opt)[0] != 0x20b:
        raise ValueError("expected ARM64 PE32+")
    cert_dir = opt + 112 + 4 * 8
    cert, size = struct.unpack_from("<II", data, cert_dir)
    if not size or cert + size != len(data) or cert % 8:
        raise ValueError("unexpected certificate table or trailing data")
    image = bytearray(data[:cert])
    for i in range(sections):
        header = opt + opt_size + 40 * i
        if image[header:header+8].rstrip(b"\0") != b".text":
            continue
        rva, length, raw = struct.unpack_from("<III", image, header + 12)
        if raw + length > len(image):
            raise ValueError(".text outside image")
        for address, before, after, label in EDITS:
            offset = address - rva
            if offset < 0 or offset + 4 > length or struct.unpack_from("<I", image, raw + offset)[0] != before:
                raise ValueError(f"unexpected instruction at RVA {address:#x}: {label}")
            struct.pack_into("<I", image, raw + offset, after)
        text_hash = digest(image[raw:raw + length])
        if text_hash != expected:
            raise ValueError("patched .text digest differs from reference")
        break
    else:
        raise ValueError("missing .text section")
    struct.pack_into("<II", image, cert_dir, 0, 0)
    struct.pack_into("<I", image, opt + 64, 0)
    struct.pack_into("<I", image, opt + 64, pe_checksum(image))
    return image, text_hash


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--output", type=Path, help="new unsigned PE; existing files refused")
    args = parser.parse_args()
    image, text_hash = prepare(args.input.read_bytes())
    print(f"Verified {len(EDITS)} MDSS edits; output .text SHA-256 {text_hash}")
    if args.output:
        with args.output.open("xb") as stream:
            stream.write(image)
        print(f"Unsigned local artifact: {args.output} ({digest(image)})")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, struct.error) as exc:
        sys.exit(str(exc))
