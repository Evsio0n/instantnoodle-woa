#!/usr/bin/env python3
"""op8records.py: read Op8Pkg/Include/Op8Records.h (the single source of the OnePlus 8 EL2 fixed DRAM records) and
check a reader of those records against it.

  op8records.py [--header H] list              every record: base, end, size, tag
  op8records.py [--header H] check [HVPM.py]    compare the offsets/sizes/tags a reader script uses with the header
  op8records.py [--header H] json               the parsed header as JSON

The reader is a Python script of your own that decodes a 900E memory read; it is not part of this repository.  Its
default path is `hvpm.py`; override it with OP8_HVPM or on the command line.
Exit status of `check`: 0 when every read the reader does matches a record, 1 when something does not.

Python module use:  import op8records; recs = op8records.load()  -> {name: {'base','size','tag','magic64'}}
"""
import json, os, pathlib, re, sys

HERE = pathlib.Path(__file__).resolve().parent
HEADER = HERE.parent / 'Include' / 'Op8Records.h'
# The post-mortem reader to check against; override with OP8_HVPM or a CLI argument.
HVPM = pathlib.Path(os.environ.get('OP8_HVPM', 'hvpm.py'))

DEFINE = re.compile(r'^\s*#define\s+(OP8_\w+)\s+(0x[0-9A-Fa-f]+|\d+)(?:U?L{0,2}|U?LL)?\b', re.M)


def defines(path=HEADER):
    text = pathlib.Path(path).read_text()
    out = {}
    for name, value in DEFINE.findall(text):
        if name in out:
            raise ValueError('%s defined twice in %s' % (name, path))
        out[name] = int(value, 0)
    return out


def load(path=HEADER):
    """Records (OP8_REC_<N>_BASE/_SIZE) and areas (OP8_<A>_BASE/_SIZE) from the header."""
    d = defines(path)
    recs = {}
    for name, base in d.items():
        m = re.fullmatch(r'OP8_(REC_)?(\w+?)_BASE', name)
        if not m:
            continue
        stem = name[:-len('_BASE')]
        size = d.get(stem + '_SIZE')
        if size is None and m.group(1):
            raise ValueError('%s has no %s_SIZE' % (name, stem))
        if size is None:
            continue            # a plain address (OP8_FB_BASE, OP8_QHEE_MP_BLOB_BASE, ...): no extent to check
        recs[m.group(2)] = {'base': base, 'size': size, 'record': bool(m.group(1)),
                            'tag': d.get(stem + '_TAG'), 'magic64': d.get(stem + '_MAGIC64'), 'define': stem}
    return recs


def tagname(v):
    return ''.join(chr(b) if 32 <= b < 127 else '.' for b in v.to_bytes(4, 'little')) if v is not None else ''


def cmd_list(recs):
    for n, r in sorted(recs.items(), key=lambda kv: (kv[1]['base'], kv[0])):
        print('%-10s %#012x..%#012x %#8x %-4s %s' % (n, r['base'], r['base'] + r['size'] - 1, r['size'],
                                                   tagname(r['tag']), 'record' if r['record'] else 'area'))
    # overlaps inside the trace area, for the record (the header documents the known ones)
    tr = sorted(((r['base'], r['base'] + r['size'], n) for n, r in recs.items() if r['record'] and n != 'DIR'))
    for i, (a0, a1, an) in enumerate(tr):
        for b0, b1, bn in tr[i + 1:]:
            if b0 < a1:
                print('overlap: %s %#x..%#x and %s %#x..%#x' % (an, a0, a1 - 1, bn, b0, b1 - 1))


def hvpm_reads(path):
    """(what, absolute address, size, tag or None) for every fixed read the reader does."""
    src = pathlib.Path(path).read_text()
    reads = []
    m = re.search(r"read_range\((0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+),[^)]*\)\)\s*\n\s*trace\s*=", src)
    if not m:
        m = re.search(r"save\('TRACE\.BIN',\s*read_range\((0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+)", src)
    if not m:
        raise ValueError('no TRACE.BIN read_range in %s' % path)
    tbase, tsize = int(m.group(1), 16), int(m.group(2), 16)
    reads.append(('TRACE.BIN', tbase, tsize, None, 'area'))
    for name, a, b in re.findall(r"report\['(\w+)'\]\s*=\s*trace\[(0x[0-9A-Fa-f]+):(0x[0-9A-Fa-f]+)\]", src):
        reads.append((name, tbase + int(a, 16), int(b, 16) - int(a, 16), None, 'slice'))
    tags = dict(re.findall(r"if\s+(\w+)\[0\]\s*==\s*(0x[0-9A-Fa-f]+)", src))
    for var, n, off in re.findall(r"(\w+)\s*=\s*struct\.unpack_from\('<(\d+)I',\s*trace,\s*(0x[0-9A-Fa-f]+)\)", src):
        t = tags.get(var)
        reads.append((var, tbase + int(off, 16), 4 * int(n), int(t, 16) if t else None, 'unpack'))
    loop = re.search(r"for\s+\w+,\s*\(tag,\s*off\)\s+in\s+enumerate\(\(([^\n]*?)\)\):\s*\n\s*(\w+)\s*=\s*struct\.unpack_from\('<(\d+)I',\s*trace,\s*off\)", src)
    if loop:
        for tag, off in re.findall(r"\('(\w{4})',\s*(0x[0-9A-Fa-f]+)\)", loop.group(1)):
            reads.append((tag.lower(), tbase + int(off, 16), 4 * int(loop.group(3)),
                          int.from_bytes(tag.encode(), 'little'), 'loop'))
    fixed = re.search(r"fixed\s*=\s*\{([^}]*)\}", src)
    if fixed:
        for name, a, n in re.findall(r"'([\w.]+)':\s*\((0x[0-9A-Fa-f]+),\s*(\d+|0x[0-9A-Fa-f]+)\)", fixed.group(1)):
            reads.append((name, int(a, 16), int(n, 0), None, 'xbl'))
    for name, a, n in re.findall(r"save\('([\w.]+)',\s*read_range\((0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+)", src):
        if name != 'TRACE.BIN':
            reads.append((name, int(a, 16), int(n, 16), None, 'area'))
    return reads


def cmd_check(recs, hvpm):
    bad = 0
    by_base = {}
    for n, r in recs.items():
        by_base.setdefault(r['base'], []).append(n)
    seen = set()
    print('reader: %s' % hvpm)
    for what, addr, size, tag, kind in hvpm_reads(hvpm):
        cands = by_base.get(addr, [])
        exact = [n for n in cands if recs[n]['size'] == size]
        if kind == 'area' and what == 'TRACE.BIN':
            exact = [n for n in cands if recs[n]['size'] == size or (n == 'TRACE' and size == defines().get('OP8_TRACE_DUMP_SIZE'))]
        tagok = [n for n in exact if tag is None or recs[n]['tag'] == tag
                 or (n == 'WDG' and tag == defines().get('OP8_REC_WDG_TAG_V1'))]
        if tagok:
            seen.update(tagok)
            print('ok        %-10s %#012x %#6x %-4s -> %s' % (what, addr, size, tagname(tag), ','.join(tagok)))
            continue
        bad += 1
        if exact:
            why = 'tag %s, header %s' % (tagname(tag), '/'.join(tagname(recs[n]['tag']) for n in exact))
        elif cands:
            why = 'size %#x, header %s' % (size, '/'.join('%s %#x' % (n, recs[n]['size']) for n in cands))
        else:
            why = 'no record starts at this address'
        print('MISMATCH  %-10s %#012x %#6x %-4s : %s' % (what, addr, size, tagname(tag), why))
    d = defines()
    lo, hi = d['OP8_TRACE_BASE'], d['OP8_TRACE_BASE'] + d['OP8_TRACE_DUMP_SIZE']
    unread = sorted((r['base'], n) for n, r in recs.items() if r['record'] and lo <= r['base'] < hi and n not in seen)
    if unread:
        print('in TRACE.BIN, not decoded by the reader (raw bytes are still in the dump):')
        for base, n in unread:
            print('          %-10s %#012x %#6x %s' % (n, base, recs[n]['size'], tagname(recs[n]['tag'])))
    print('%d mismatch(es)' % bad)
    return 1 if bad else 0


def main(argv):
    header = HEADER
    if len(argv) > 2 and argv[1] == '--header':
        header = pathlib.Path(argv[2]); argv = [argv[0]] + argv[3:]
    cmd = argv[1] if len(argv) > 1 else 'list'
    recs = load(header)
    if cmd == 'list':
        cmd_list(recs); return 0
    if cmd == 'json':
        print(json.dumps(recs, indent=1)); return 0
    if cmd == 'check':
        return cmd_check(recs, pathlib.Path(argv[2]) if len(argv) > 2 else HVPM)
    print(__doc__); return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv))
