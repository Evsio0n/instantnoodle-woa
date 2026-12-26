#!/usr/bin/env python3
"""op8streams.py: the OS-side APPS SMMU streams our Windows drivers need at EL2, taken from the phone's own vendor
device tree, written as a C table for Op8El2Dxe StreamRoutes.c and HostRoutes.inc.

Why: at EL2 there is no hypervisor, so the APPS SMMU routes Windows'
DSP drivers rely on are built by our firmware only, from generated data, never typed by hand; the drivers only check
that a route exists.  The DSPs' own streams come from QHEE's recorded table (StreamRoutes.c, bits 0 and 1); the
streams a DSP uses on behalf of the OS (audio DMA buffers, FastRPC sessions) are what QHEE never had and what Linux
takes from the device tree's `iommus` (the Windows analogue of Linux's lemans-el2.dtso).  This script is that step.

  op8streams.py [--dts DTS] [--out H]          write the header (default Drivers/Op8El2Dxe/Op8DtStreams.h)
  op8streams.py [--dts DTS] [--out H] --check  exit 1 if the checked-in header is not what the DTS gives
  op8streams.py [--dts DTS] --list             print the entries and the notes, write nothing

DTS: the phone's vendor device tree as dtc decompiles it (default: r10-board.dts in the current directory, or OP8_DTS;
`dtc -I dtb -O dts` with labels).  Only the dtc output form is parsed: one property per
statement, cells as plain numbers (no &label references), `label: name {` node openings.

Selection (RULES below): a node is taken by its `compatible` and, where the DT has several nodes of that compatible,
by its parent's `compatible` or its `label`; never by a SID.  For each taken node every `iommus` specifier that names
the APPS SMMU (compatible "qcom,qsmmu-v500", reg base 0x15000000, #iommu-cells 2) gives one entry: SID = cell 1, SMR
mask = cell 2.  `qcom,smmu-sid-mask` (a 64-bit property of msm-audio-ion) is copied as it is: it is NOT an SMR mask but
the SID bits the client carries in DMA address bits 32 and up (msm_audio_ion.c: sid & mask << 32), noted for the
drivers.  Checks (any failure: exit 2, nothing written): every rule takes at least one node; no taken node or ancestor
has status "disabled"/"fail"; SID and mask fit 15 bits; the SID lies in a TBU's qcom,stream-id-range; no two entries
match a common stream (with sCR0.SMCFCFG that would be a stream-match conflict).  Other nodes whose `iommus` match a
stream of an entry are listed as notes in the header (e.g. the AudioReach copy of msm-audio-ion).
"""
import os, argparse, hashlib, pathlib, re, sys

HERE = pathlib.Path(__file__).resolve().parent
OUT = HERE.parent / 'Drivers' / 'Op8El2Dxe' / 'Op8DtStreams.h'
# The vendor device tree to read; override with OP8_DTS or --dts.
DTS = pathlib.Path(os.environ.get('OP8_DTS', 'r10-board.dts'))
APPS_SMMU_BASE = 0x15000000

#
# What to take.  bit = the QHEE_EL2_DSP_STREAMS bit that selects the entries (Op8El2Config.h); owner = the Windows
# driver that uses the stream (4 characters, also the record tag in 'DSPS').
#
RULES = [
    dict(bit=2, owner='ADSP', what='audio DMA buffers of the APR audio stack (op8adsp ring.inc / stream.inc, ASM writes)',
         compatible='qcom,msm-audio-ion', parent_compatible='qcom,msm-audio-apr'),
    dict(bit=3, owner='SLPI', what='SDSP FastRPC sessions (op8slpi)',
         compatible='qcom,msm-fastrpc-compute-cb', parent_compatible='qcom,msm-fastrpc-compute', label='sdsprpc-smd'),
    # Bits 4 and 5 are host-controller streams, used by Op8El2Dxe HostRoutes.inc
    # (QHEE_EL2_HOST_STREAMS), not by StreamRoutes.c (its QHEE_DSPS_DT_BITS is 0x0C, so it passes over them).
    dict(bit=4, owner='USB0', what='USB 3.0 controller on the USB-C port as Windows host (URS0: \'reg\' is its _CRS base)',
         compatible='qcom,dwc-usb3-msm', reg=0x0A600000),
    dict(bit=5, owner='PCI2', what='PCIe2: root port and the SDX55 modem (01:00.0), MHI rings and buffers',
         compatible='qcom,pci-msm', cells=('linux,pci-domain', 2), iommu_map=True),
]


class Node:
    def __init__(self, name, parent, line):
        self.name, self.parent, self.line, self.props, self.children = name, parent, line, {}, []

    @property
    def path(self):
        if self.parent is None:
            return '/'
        p = self.parent.path
        return (p if p != '/' else '') + '/' + self.name

    def strings(self, prop):
        return [v for k, v in self.props.get(prop, []) if k == 'str']

    def cells(self, prop):
        out = []
        for k, v in self.props.get(prop, []):
            if k != 'cells':
                raise ValueError('%s %s: not cells' % (self.path, prop))
            out += v
        return out


TOKEN = re.compile(r'\s+|/\*.*?\*/|//[^\n]*', re.S)


def parse(text):
    """dtc-output DTS -> root Node.  Small recursive-descent reader over the whole text."""
    i, n = 0, len(text)
    root, cur = None, None

    def line_at(pos):
        return text.count('\n', 0, pos) + 1

    def skip(pos):
        while pos < n:
            m = TOKEN.match(text, pos)
            if not m or m.end() == pos:
                break
            pos = m.end()
        return pos

    def value(pos):
        parts = []
        while True:
            pos = skip(pos)
            c = text[pos]
            if c == '<':
                end = text.index('>', pos)
                cells = []
                for t in text[pos + 1:end].split():
                    if t.startswith('&'):
                        raise ValueError('line %d: phandle reference %s (only dtc numeric output is parsed)' % (line_at(pos), t))
                    cells.append(int(t, 0))
                parts.append(('cells', cells)); pos = end + 1
            elif c == '"':
                j = pos + 1
                while text[j] != '"':
                    j += 2 if text[j] == '\\' else 1
                parts.append(('str', text[pos + 1:j])); pos = j + 1
            elif c == '[':
                end = text.index(']', pos)
                parts.append(('bytes', bytes(int(b, 16) for b in text[pos + 1:end].split()))); pos = end + 1
            else:
                raise ValueError('line %d: unexpected %r in a value' % (line_at(pos), text[pos:pos + 20]))
            pos = skip(pos)
            if text[pos] == ',':
                pos += 1; continue
            if text[pos] == ';':
                return parts, pos + 1
            raise ValueError('line %d: expected , or ; after a value' % line_at(pos))

    HEAD = re.compile(r'((?:[A-Za-z_][\w]*:\s*)*)([^\s{};=:]+)\s*(\{|=|;)')
    while True:
        i = skip(i)
        if i >= n:
            break
        if text.startswith('/dts-v1/', i) or text.startswith('/memreserve/', i) or text.startswith('/plugin/', i):
            i = text.index(';', i) + 1; continue
        if text.startswith('};', i):
            if cur is None:
                raise ValueError('line %d: unbalanced };' % line_at(i))
            cur = cur.parent; i += 2; continue
        m = HEAD.match(text, i)
        if not m:
            raise ValueError('line %d: cannot parse %r' % (line_at(i), text[i:i + 40]))
        name, kind = m.group(2), m.group(3)
        if kind == '{':
            node = Node(name, cur, line_at(i))
            if cur is None:
                if name != '/':
                    raise ValueError('line %d: first node is %s, not /' % (line_at(i), name))
                if root is not None:
                    raise ValueError('line %d: second root node (overlays are not supported)' % line_at(i))
                root = node
            else:
                cur.children.append(node)
            cur = node; i = m.end(); continue
        if cur is None:
            raise ValueError('line %d: property outside a node' % line_at(i))
        if kind == ';':
            cur.props[name] = []; i = m.end(); continue
        parts, i = value(m.end())
        cur.props[name] = parts
    if cur is not None:
        raise ValueError('unterminated node %s' % cur.path)
    return root


def walk(node):
    yield node
    for c in node.children:
        yield from walk(c)


def disabled(node):
    while node is not None:
        s = node.strings('status')
        if s and s[0] not in ('okay', 'ok'):
            return node.path + ' status "' + s[0] + '"'
        node = node.parent
    return None


def overlap(a, b):
    """Two SMRs (sid, mask) match a common stream when their IDs agree on every bit neither masks."""
    return ((a[0] ^ b[0]) & ~(a[1] | b[1]) & 0x7FFF) == 0


def build(dts_path):
    raw = pathlib.Path(dts_path).read_bytes()
    root = parse(raw.decode('utf-8'))
    nodes = list(walk(root))
    smmus = [x for x in nodes if 'qcom,qsmmu-v500' in x.strings('compatible') and x.props.get('reg')
             and x.cells('reg')[0] == APPS_SMMU_BASE]
    if len(smmus) != 1:
        raise SystemExit('expected one APPS SMMU (qcom,qsmmu-v500 at %#x), found %d' % (APPS_SMMU_BASE, len(smmus)))
    smmu = smmus[0]
    ph = smmu.cells('phandle')[0]
    ncells = smmu.cells('#iommu-cells')[0]
    if ncells != 2:
        raise SystemExit('%s: #iommu-cells %d, expected 2 (SID, mask)' % (smmu.path, ncells))
    tbus = [(x.name, *x.cells('qcom,stream-id-range')) for x in smmu.children
            if 'qcom,qsmmuv500-tbu' in x.strings('compatible') and x.props.get('qcom,stream-id-range')]

    def tbu_of(sid):
        hit = [t for t in tbus if t[1] <= sid < t[1] + t[2]]
        return hit[0] if len(hit) == 1 else None

    def specs(node):
        c = node.cells('iommus') if node.props.get('iommus') else []
        return [tuple(c[k:k + 1 + ncells]) for k in range(0, len(c), 1 + ncells)]

    def mapped(node):
        """iommu-map <rid phandle sid length> (PCI bindings; no iommu-map-mask here): one stream per requester ID."""
        c = node.cells('iommu-map') if node.props.get('iommu-map') else []
        if len(c) % 4 or node.props.get('iommu-map-mask'):
            raise SystemExit('%s: iommu-map is not a list of <rid phandle sid length>' % node.path)
        base = node.cells('qcom,smmu-sid-base')[0] if node.props.get('qcom,smmu-sid-base') else None
        out = []
        for k in range(0, len(c), 4):
            rid, p, sid, length = c[k:k + 4]
            if length != 1 or (base is not None and not base <= sid < base + 0x80):
                raise SystemExit('%s: iommu-map entry rid %#x sid %#x length %d' % (node.path, rid, sid, length))
            out.append((p, sid, 0))
        return out

    entries, notes = [], []
    for r in RULES:
        taken = [x for x in nodes if r['compatible'] in x.strings('compatible')
                 and (not r.get('parent_compatible') or (x.parent is not None and r['parent_compatible'] in x.parent.strings('compatible')))
                 and (not r.get('label') or r['label'] in x.strings('label'))
                 and (r.get('reg') is None or (x.props.get('reg') and x.cells('reg')[0] == r['reg']))
                 and (not r.get('cells') or (x.props.get(r['cells'][0]) and x.cells(r['cells'][0]) == [r['cells'][1]]))]
        if not taken:
            raise SystemExit('rule %s/%s: no node' % (r['owner'], r['compatible']))
        for x in taken:
            why = disabled(x)
            if why:
                raise SystemExit('%s is disabled (%s)' % (x.path, why))
            mine = [s for s in (mapped(x) if r.get('iommu_map') else specs(x)) if s[0] == ph]
            if not mine:
                raise SystemExit('%s: no iommus specifier for %s' % (x.path, smmu.path))
            for _, sid, mask in mine:
                if sid > 0x7FFF or mask > 0x7FFF:
                    raise SystemExit('%s: SID %#x mask %#x do not fit an SMR' % (x.path, sid, mask))
                tbu = tbu_of(sid)
                if tbu is None:
                    raise SystemExit('%s: SID %#x is in no single TBU stream-id-range' % (x.path, sid))
                sm = x.cells('qcom,smmu-sid-mask') if x.props.get('qcom,smmu-sid-mask') else None
                smv = None
                if sm is not None:
                    smv = 0
                    for c in sm:
                        smv = smv << 32 | c
                entries.append(dict(bit=r['bit'], owner=r['owner'], what=r['what'], sid=sid, mask=mask, sidmask=smv,
                                    path=x.path, line=x.line, tbu=tbu, label=(x.strings('label') or [''])[0],
                                    rule='compatible "%s"%s%s' % (r['compatible'],
                                          ' under "%s"' % r['parent_compatible'] if r.get('parent_compatible') else '',
                                          ', label "%s"' % r['label'] if r.get('label') else '')
                                         + (', reg %#x' % r['reg'] if r.get('reg') is not None else '')
                                         + (', %s %d, iommu-map' % r['cells'] if r.get('cells') else '')))
    for a in range(len(entries)):
        for b in range(a + 1, len(entries)):
            if overlap((entries[a]['sid'], entries[a]['mask']), (entries[b]['sid'], entries[b]['mask'])):
                raise SystemExit('entries %s and %s match a common stream' % (entries[a]['path'], entries[b]['path']))
    taken_paths = {e['path'] for e in entries}
    for x in nodes:
        if x.path in taken_paths:
            continue
        for s in specs(x):
            if s[0] != ph:
                continue
            for e in entries:
                if overlap((s[1], s[2]), (e['sid'], e['mask'])):
                    notes.append('%s (line %d) iommus <%#x %#x> also matches %#x: not taken (%s)%s' % (
                        x.path, x.line, s[1], s[2], e['sid'],
                        'compatible "%s"' % ((x.strings('compatible') or ['-'])[0]),
                        ', ' + disabled(x) if disabled(x) else ''))
    return raw, smmu, tbus, entries, notes


def header(dts_path, raw, smmu, entries, notes):
    sha = hashlib.sha256(raw).hexdigest()
    L = []
    w = L.append
    w('/** @file')
    w('  Op8DtStreams.h: OS-side APPS SMMU streams of the OnePlus 8 Windows drivers, from the phone\'s vendor device')
    w('  tree.  GENERATED by Op8Pkg/Tools/op8streams.py -- do not edit; run it again (--check tells whether this file')
    w('  is current).  Used by Op8El2Dxe StreamRoutes.c (QHEE_EL2_DSP_STREAMS bits 2 and 3)')
    w('  and HostRoutes.inc (QHEE_EL2_HOST_STREAMS bits 4 and 5).')
    w('')
    w('  Source:  vendor device tree (see Tools/op8streams.py)')
    w('           SHA-256 %s, %d bytes' % (sha, len(raw)))
    w('  SMMU:    %s (phandle %#x, #iommu-cells 2: SID, SMR mask)' % (smmu.path, smmu.cells('phandle')[0]))
    w('')
    w('  Entries (switch bit, owner, SID, SMR mask, node, how it was selected):')
    for e in entries:
        w('    bit %d %s SID %#06x mask %#06x  %s' % (e['bit'], e['owner'], e['sid'], e['mask'], e['path']))
        w('          line %d; %s; TBU %s <%#x %#x>%s' % (e['line'], e['rule'], e['tbu'][0], e['tbu'][1], e['tbu'][2],
                                                       '; qcom,smmu-sid-mask %#x' % e['sidmask'] if e['sidmask'] is not None else ''))
        w('          use: %s' % e['what'])
    w('')
    w('  Other nodes whose iommus match a stream of an entry (not taken):')
    for n in notes or ['(none)']:
        w('    ' + n)
    w('')
    w('  qcom,smmu-sid-mask is not an SMR mask: msm_audio_ion.c puts (SID & that mask) into DMA address bits 32 and up,')
    w('  and the client strips them again as stream-ID bits; op8adsp stream.inc does the same (address PA | 1 << 32).')
    w('')
    w('  SPDX-License-Identifier: BSD-2-Clause-Patent')
    w('**/')
    w('')
    w('#ifndef OP8_DT_STREAMS_H_')
    w('#define OP8_DT_STREAMS_H_')
    w('')
    w('#define OP8_DT_STREAMS_SOURCE_SHA32  0x%sU    // first 4 bytes of the source\'s SHA-256, as hex above' % sha[:8].upper())
    w('#define OP8_DT_STREAMS_COUNT         %dU' % len(entries))
    owners = sorted({e['owner'] for e in entries})
    for o in owners:
        v = int.from_bytes(o.encode('ascii'), 'little')
        w('#define OP8_DT_STREAM_OWNER_%s     0x%08XU    // \'%s\'' % (o, v, o))
    w('')
    w('typedef struct {')
    w('  UINT32         Bit;           // switch bit: QHEE_EL2_DSP_STREAMS (0..3) or QHEE_EL2_HOST_STREAMS (4, 5)')
    w('  UINT32         Owner;         // OP8_DT_STREAM_OWNER_*: the Windows driver that uses the stream')
    w('  UINT16         Sid;           // iommus cell 1: stream ID')
    w('  UINT16         Mask;          // iommus cell 2: SMR mask')
    w('  UINT32         Line;          // line of the node in the source')
    w('  UINT64         SidAddrMask;   // qcom,smmu-sid-mask (SID bits carried in address bits 32+), 0 if absent')
    w('} OP8_DT_STREAM;')
    w('')
    w('STATIC CONST OP8_DT_STREAM  mOp8DtStreams[OP8_DT_STREAMS_COUNT] = {')
    for e in entries:
        w('  { BIT%d, OP8_DT_STREAM_OWNER_%s, 0x%04X, 0x%04X, %5d, 0x%016XULL },   // %s' % (
            e['bit'], e['owner'], e['sid'], e['mask'], e['line'], e['sidmask'] or 0, e['path']))
    w('};')
    w('')
    w('#endif // OP8_DT_STREAMS_H_')
    return '\n'.join(L) + '\n'


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--dts', default=str(DTS))
    ap.add_argument('--out', default=str(OUT))
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--list', action='store_true')
    a = ap.parse_args()
    raw, smmu, tbus, entries, notes = build(a.dts)
    if a.list:
        for e in entries:
            print('bit %d %s SID %#06x mask %#06x sid-mask %s %s (line %d, TBU %s)' % (
                e['bit'], e['owner'], e['sid'], e['mask'], '-' if e['sidmask'] is None else hex(e['sidmask']), e['path'],
                e['line'], e['tbu'][0]))
        for n in notes:
            print('note: ' + n)
        return 0
    text = header(a.dts, raw, smmu, entries, notes)
    out = pathlib.Path(a.out)
    if a.check:
        ok = out.exists() and out.read_text() == text
        print('%s: %s' % (out, 'current' if ok else 'NOT what %s gives' % a.dts))
        return 0 if ok else 1
    out.write_text(text)
    print('wrote %s: %d entries, source sha256 %s' % (out, len(entries), hashlib.sha256(raw).hexdigest()[:8]))
    return 0


if __name__ == '__main__':
    sys.exit(main())
