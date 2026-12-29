#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Prepare the private board-table header for the IN2010 power-table DXE."""
from pathlib import Path
import argparse
import hashlib
import zlib

FILES = {
    'OP8GMU1.aml': 'f938fb2522200c5913344142d3e06b8ec72b6613e59d0b1a8e7e4ba7df8ec813',
    'OP8GPU3D.aml': '769e90c3145d29858d2e2602e22e49517d116f4a27bb00f60285c34590cb9f2d',
    'PepSmmu.aml': '7598273a31e652c16113e7dc2f7d81340c962d2381f724a61d6976144e718176',
    'GPU587.aml': '2e5af1e7c539e3e8a2b8d3866d57362fca45ddcdee0c0de870a958453884ea6a',
}


def read(root, name):
    buf = (root / name).read_bytes()
    if hashlib.sha256(buf).hexdigest() != FILES[name] or buf[:4] != b'SSDT' or sum(buf) % 256:
        raise ValueError(f'Unexpected revision of {name}')
    return buf


def normalize(table, field):
    if table.count(field) != 1:
        raise ValueError('Expected exactly one board field')
    width = 4 if field.startswith(b'_HRV') else 8
    offset = table.index(field) + len(field) - width
    out = bytearray(table)
    out[offset:offset+width] = bytes(width)
    out[9] = 0
    return bytes(out), offset


def edits(before, after):
    # The table is small. Look for the nearest equal 24-byte run.
    i = j = 0
    fresh, steps = bytearray(), []
    while j < len(after):
        start = i
        while i < len(before) and j < len(after) and before[i] == after[j]:
            i += 1
            j += 1
        if i > start:
            steps.append((start, i-start))
        if j == len(after):
            break
        skip, take = len(before)-i, len(after)-j
        if i < len(before):
            for dist in range(1, min(6000, skip + take)):
                match = next((k for k in range(dist+1)
                              if after[j+dist-k:j+dist-k+24] == before[i+k:i+k+24]), None)
                if match is not None:
                    skip, take = match, dist-match
                    break
        if take:
            steps.append((len(before)+len(fresh), take))
            fresh.extend(after[j:j+take])
        i += skip
        j += take
    both = before + fresh
    if len(fresh) >= 4000 or b''.join(both[x:x+n] for x,n in steps) != after:
        raise ValueError('Unexpected graphics table layout')
    return fresh, steps


def array(name, data):
    return 'static UINT8 %s[]={%s};\n' % (name, ','.join(map(str, data)))


def generate(root):
    tag = b'\x0e' + (0x5045505452414345).to_bytes(8, 'little')
    old, a = normalize(read(root, 'OP8GMU1.aml'), tag)
    pep = read(root, 'PepSmmu.aml')
    _, b = normalize(pep, tag)
    hrv = b'_HRV\x0c\x0d\xf0\xfe\xca'
    before, x = normalize(read(root, 'OP8GPU3D.aml'), hrv)
    after, y = normalize(read(root, 'GPU587.aml'), hrv)
    fresh, steps = edits(before, after)
    result = array('pepTable', pep)
    result += f'#define OP8_NEW_MARKER {b}\n#define OP8_OLD_MARKER {a}\n'
    result += f'#define OP8_OLD_BYTES {len(old)}\n#define OP8_OLD_CRC 0x{zlib.crc32(old):08x}u\n'
    result += array('gpuNew', fresh)
    result += 'static CONST UINT32 gpuSteps[][2]={%s};\n' % ','.join('{%d,%d}' % pair for pair in steps)
    result += f'#define OP8_GPU_BYTES {len(before)}\n#define OP8_GPU_REVISION {x}\n'
    result += f'#define OP8_GPU587_REVISION {y}\n#define OP8_GPU_CRC 0x{zlib.crc32(before):08x}u\n'
    result += f'#define OP8_GPU587_BYTES {len(after)}\n#define OP8_GPU587_CRC 0x{zlib.crc32(after):08x}u\n'
    if hashlib.sha256(result.encode()).hexdigest() != '8c99e1052251716c44ad656d5e6b575fbb9c9c164036ed39afd56b3b15a57150':
        raise ValueError('Generated board header differs from the validated input')
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('local_aml_directory', type=Path)
    parser.add_argument('out', type=Path)
    args = parser.parse_args()
    text = generate(args.local_aml_directory)
    args.out.mkdir(parents=True, exist_ok=True)
    with (args.out / 'Tables.h').open('w', encoding='ascii', newline='\n') as f:
        f.write(text)
