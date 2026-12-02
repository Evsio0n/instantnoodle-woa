# SPDX-License-Identifier: MIT
"""Emit the board power packages used by the IN2010 GPU miniport profile.

The component ordinals and state counts are the hardware interface contract
with the selected GPU0.PMCL. Only graphics component 1 votes resources.
The per-state policy follows the SM8250 pipa power description with IN2010
resources, clocks and bus voting policy as documented in README.md.
"""
# Number of F-states and number of P-states in each successive P-state set.
STATE_COUNTS = [
    (2, [2, 2, 5, 10, 50, 2]),
    (2, [2, 2]),
    (3, [2, 2, 10, 56]),
    (3, [2, 2, 6, 56]),
    (3, [3, 3, 7, 111, 111, 4]),
    (2, [2, 2, 1]),
    (2, [2, 2, 10, 50, 2, 4]),
    (2, [2, 2, 10, 50, 2, 4]),
    (2, [2, 2, 10, 50, 2, 4]),
    (2, [2, 2, 10, 50, 2, 4]),
    (2, [2, 2, 10, 50, 2, 4]),
    (2, [2, 2, 10, 50, 2, 4]),
]
shape = {i: (nf, list(enumerate(counts))) for i, (nf, counts) in enumerate(STATE_COUNTS)}

FINIT = {0: (1, 0, 0), 1: (1, 1, 1), 2: (0, 2, 2), 3: (0, 2, 2), 4: (2, None, 2), 5: (0, 0, 0)}
for k in range(6, 12): FINIT[k] = (1, 0, 0)
DISP = {0: (0, 0, 0), 1: None, 2: (0, 0, 0), 3: (1, 1, 1), 4: (35, 35, 35), 5: (0, 0, 0)}
EXT = {0: (0, 0, 0), 1: None, 2: (1, 1, 1), 3: (35, 35, 35), 4: (0, 0, 0), 5: (0, 0, 0)}
PSET = {0: DISP, 1: {0: (0, 0, 0), 1: (1, 1, 1)}, 2: {0: (0, 0, 0), 1: None, 2: (2, 2, 2), 3: None},
        3: {0: (0, 0, 0), 1: None, 2: (2, 2, 2), 3: None},
        4: {0: (None, 0, 2), 1: (None, 1, 2), 2: (None, 5, None), 3: (108, 108, 108), 4: (110, 110, 110), 5: (None, 3, 3)},
        5: {0: (0, 0, 0), 1: (0, 1, 0), 2: (0, 0, 0)}}
for k in range(6, 12): PSET[k] = EXT
NAMES = ['G%dMD' % i for i in range(10)] + ['GKMD', 'GLMD']

def P(items, ind):
    pad = ' ' * ind
    return 'Package (0x%02X)\n%s{\n%s\n%s}' % (len(items), pad, ',\n'.join(pad + '    ' + x for x in items), pad)
def S(x): return '"%s"' % x
def N(v): return {0: 'Zero', 1: 'One'}.get(v, '0x%X' % v)
def res(kind, *args, ind): return P([S(kind), P(list(args), ind + 4)], ind)

def graphics(ind):
    """pipa G1MD component 1 without its two BUSARB entries."""
    i = ind + 4
    def clk(n, *a): return res('CLOCK', S(n), *a, ind=i + 4)
    def fsw(n, v): return res('FOOTSWITCH', S(n), N(v), ind=i + 4)
    f0 = P([S('ENTER'), fsw('cx_gdsc', 1), clk('gpu_cc_cxo_clk', 'One'), clk('gcc_ddrss_gpu_axi_clk', 'One'),
            clk('gpu_cc_cx_gmu_clk', 'One'), clk('gcc_gpu_memnoc_gfx_clk', 'One'),
            clk('gpu_cc_cx_gmu_clk', '0x03', '0x0BEBC200', '0x03')], i + 4)
    f1 = P([S('ENTER'), clk('gcc_gpu_memnoc_gfx_clk', '0x02'), clk('gpu_cc_cx_gmu_clk', '0x02'),
            clk('gcc_ddrss_gpu_axi_clk', '0x02'), clk('gpu_cc_cxo_clk', '0x02'), fsw('cx_gdsc', 2)], i + 4)
    wa = P([S('PSTATE'), 'One', fsw('cx_gdsc_wa_gemnoc', 2), res('DELAY', 'One', ind=i + 8), fsw('cx_gdsc_wa_gemnoc', 1)], i + 4)
    return [P([S('FSTATE'), 'Zero', f0], i), P([S('FSTATE'), 'One', f1], i),
            P([S('INIT_FSTATE'), 'One'], i), P([S('PRELOAD_FSTATE'), 'One'], i), P([S('ABANDON_FSTATE'), 'One'], i),
            P([S('PSTATE_SET'), 'Zero', P([S('PSTATE'), 'Zero'], i + 4), wa, P([S('PRELOAD_PSTATE'), 'Zero'], i + 4),
               P([S('PREPARE_PSTATE'), 'Zero'], i + 4), P([S('ABANDON_PSTATE'), 'Zero'], i + 4)], i),
            P([S('PSTATE_SET'), 'One', P([S('PSTATE'), 'Zero'], i + 4), P([S('PSTATE'), 'One'], i + 4), P([S('PRELOAD_PSTATE'), 'One'], i + 4),
               P([S('PREPARE_PSTATE'), 'One'], i + 4), P([S('ABANDON_PSTATE'), 'One'], i + 4)], i)]

def empty(c, ind):
    i = ind + 4
    nf, sets = shape[c]
    out = [P([S('FSTATE'), N(f)], i) for f in range(nf)]
    for name, v in zip(('INIT_FSTATE', 'PRELOAD_FSTATE', 'ABANDON_FSTATE'), FINIT[c]):
        if v is not None: out.append(P([S(name), N(v)], i))
    for idx, n in sets:
        body = [S('PSTATE_SET'), N(idx)] + [P([S('PSTATE'), N(k)], i + 4) for k in range(n)]
        misc = PSET[c].get(idx)
        if misc:
            for name, v in zip(('PRELOAD_PSTATE', 'PREPARE_PSTATE', 'ABANDON_PSTATE'), misc):
                if v is not None: assert v < n; body.append(P([S(name), N(v)], i + 4))
        out.append(P(body, i))
    return out

def emit_methods():
    methods = []
    for c, name in enumerate(NAMES):
        ind = 20
        comp = [S('COMPONENT'), N(c)] + (graphics(ind) if c == 1 else empty(c, ind))
        dev = P([S('DEVICE'), S('\\\\_SB.GPU0'), P(comp, ind)], 16)
        methods.append('            Method (%s, 0, NotSerialized)\n            {\n                Return (Package (One)\n                {\n'
                       '                %s\n                })\n            }\n' % (name, dev))
    return "\n".join(methods)
