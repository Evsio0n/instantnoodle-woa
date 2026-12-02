#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the segment 0, buses 0 and 1 MCFG for the prepared IN2010 ECAM."""
import argparse
import struct
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("output", type=Path)
args = parser.parse_args()
allocation = struct.pack("<QHBBI", 0x60000000, 0, 0, 1, 0)
body = bytes(8) + allocation
header = struct.pack("<4sIBB6s8sI4sI", b"MCFG", 36 + len(body), 1, 0,
                     b"OP8MU ", b"OP8MCFG ", 1, b"OP8 ", 1)
table = bytearray(header + body)
table[9] = -sum(table) & 0xff
args.output.write_bytes(table)
