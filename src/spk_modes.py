#!/usr/bin/env python3
"""spk_modes.py - the 7.1 speaker mode ent71 from ent51, with Creative's own module for 7.1 speakers (2026-12-22).

Windows changes the speaker setup by loading another 'spatializer' (SpatialEnter5.1 / 7.1) into an otherwise unchanged chain.
ent51 leaves that module's side outputs unused, but the EQ behind it already reads them, so the 7.1 module only has to be linked to the same addresses:
  - its code, linked here from your CTEXFIFX.sys, goes to free program memory (PC 0x7000; 0x3f2c, the 5.1 one's place, is 3 words too short for 7.1),
  - its two constants go where the 5.1 module had its own,
  - the load's LAST 'add task' command for the module (list B, given while the DSP is suspended) names 0x7000 instead of 0x3f2c. Nothing is swapped live.
ent71: an 8-lane stream, the side lanes into the DSP's side inputs (sums 8 / 9); the CMSS-3D level sliders also move the sides, at 0.44 / 0.9 of the rears as
  Windows does for the virtual 7.1 of Headphones (no trace of 7.1 speakers in Entertainment mode; by ear on a Titanium 2026-12-23: sides clearly quieter than the rears).
  The side channels go to the side speakers instead of the 5.1 mix into fronts and rears (FOLD). Heard on the Titanium: green front, black rear, orange center / sub, gray side.
  20K1 cards (heard on an XtremeGamer 2026-12-24): the sides on the fourth contact of the gray (right) and orange (left) jack.

Usage (from the repo's folder): python3 src/spk_modes.py [ent71]
Out: firmware/xfi20k1-dsp-<mode>.bin, firmware/xfi20k2-dsp-<mode>.bin (contain Creative's code: never publish, git-ignored)"""
import json, os, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__)); os.chdir(os.path.join(HERE, '..')); sys.path.insert(0, HERE)
import dspdump, dspload as dl	# noqa: E402

PC5, PC5B, EQ, PC = 0x3f2c, 0x3fa8, 0x4024, 0x7000	# the 5.1 module's two copies, the EQ behind it, where the new module goes
M5, MEQ = '0xe1ed0', '0x107568'
MODES = {'ent71': dict(mod='0xe6f70', what='Entertainment, 7.1 speakers', channels=8)}
M25, W, WAITEQ = 0x1ffffff, 1, 6
GP = lambda i: 0x106000 + 4 * i						# DSP core 3's parameter memory: ports 0x400.., YGP constants 0x600..
PT, PS, PCUR = 0x154000, 0x158000, 0x150000				# mixer parameter: target, slope, current value
P = dict(L=0x7fc, R=0x7fd, BL=0x800, BR=0x801, C=0x804, SL=0x808, SR=0x809)	# the upmix's output levels in ent51

def sysfile():
    want = next(l.split()[3] for l in open('recipes/ent51/winmode_seq.txt') if l.startswith('#FILE') and 'CTEXFIFX' in l)
    import hashlib
    for f in os.listdir('creative'):
        d = open(os.path.join('creative', f), 'rb').read()
        if f.lower() == 'ctexfifx.sys' and hashlib.sha256(d).hexdigest() == want: return d
    sys.exit('creative/CTEXFIFX.sys (driver 2.30) missing or another version')

def derive(data, off, prog, pc):
    """how Windows linked module `off` at pc: ({section: displacement}, {(section, port): address}); every word must be the module's"""
    mod, syms, words, rel = dl.load_module(data, off); disp, bind = {}, {}
    for va, sym, t in rel:
        sn = dspdump.sec_name(mod, sym['sec']); shift, width = dl.decode(t); L = dl.window(t, words[va])
        if t & ~0x4000 == 0x2016: continue
        m = (1 << dl.addr_bits(width)) - 1; c = dl.get_field(prog, pc + va, L, shift, width) & m
        k, v, d = ((sn, sym['name']), (c - sym.get('addend', 0)) & m, bind) if sn in dl.PER_SYMBOL else (sn, (c - (dl.get_field(words, va, L, shift, width) & m)) & m, disp)
        assert d.setdefault(k, v) == v, (off, k)
    out, _ = dl.link(mod, words, rel, pc, deltas=disp, sym_bind=bind)
    assert all(not (a ^ prog[pc + i]) & M25 for i, a in enumerate(out)), f'{off} at {pc:#x}: the loaded program is not this module'
    return disp, bind

def controls71(m):
    n = 0
    for c in m['controls']:
        if c['name'] in ('DSP CMSS-3D Level Playback Volume', 'DSP CMSS-3D Surround Level Playback Volume'):
            for s in c['states']:
                w = {int(a, 16): int(v, 16) for a, v in s['writes']}
                for side, back in (('SL', 'BL'), ('SR', 'BR')):
                    v = round(w[PT + 4 * P[back]] * 0.44 / 0.9)
                    s['writes'] += [[f'{PT + 4 * P[side]:#x}', f'{v:#x}'], [f'{PS + 4 * P[side]:#x}', '0x0'], [f'{PCUR + 4 * P[side]:#x}', f'{v:#x}']]
                n += 1
    assert n == 73 + 118, n

# 5.1 has no side speakers: ent51's mixer adds the side channels, after the DSP's first stage, to the fronts (0.5) and the rears (0.866). Windows' 7.1 gives them their
# own places on the same two buses at 1.0 (Game trace xfi_20261110_020045, 5.1 at 216 s against 7.1 at 194 s: exactly these connections; the DSP reads the places in both).
# Heard on the card without this (user, 2026-12-23): the side voices on the front and the rear jack. (slot, source, sum in 5.1, sum in 7.1 or None = unused)
FOLD = [(0x5c1, 0x814, 0xdc, 0xf4), (0x5c2, 0x816, 0xdd, 0xf5), (0x5c3, 0x819, 0xde, 0xf6), (0x5c5, 0x81e, 0xdf, 0xf7), (0x5cc, 0x824, 0xe0, 0xf8), (0x5cd, 0x826, 0xe1, 0xf9), (0x5cf, 0x829, 0xe2, 0xfa), (0x5d1, 0x82e, 0xe3, 0xfb),
        (0x5c7, 0x814, 0xe4, None), (0x5c8, 0x816, 0xe5, None), (0x5ca, 0x819, 0xe6, None), (0x5cb, 0x81e, 0xe7, None), (0x5d2, 0x824, 0xe8, None), (0x5d3, 0x826, 0xe9, None), (0x5d5, 0x829, 0xea, None), (0x5d7, 0x82e, 0xeb, None),
        (0x63f, 0x9d8, 0xc8, 0xce), (0x642, 0xdd8, 0xc9, 0xcf), (0x641, 0x9d8, 0xca, None), (0x643, 0xdd8, 0xcb, None)]
def sides_direct(st):
    out = []
    for slot, x, s51, s71 in sorted(FOLD, key=lambda f: f[3] is not None):		# the additions to the rears off first
        a = 0x140000 + 8 * slot; lo, hi = st[a], st[a + 4]; g = st[PT + 4 * (lo >> 18 & 0xfff)] / 2 ** 24
        assert lo & 3 == 0 and lo >> 4 & 0x3fff == x and hi == 0x80000000 | s51 and abs(g - (0.866 if s71 is None else 0.5)) < 0.001, f'mixer slot {slot:#x} is not the 5.1 one'
        out += [(a, 0xffe1), (a + 4, 0)] if s71 is None else [(a, 0x1c00 << 18 | x << 4 | 1), (a + 4, 0x80000000 | s71)]
    taken = {v & 0xfff for a, v in st.items() if 0x140000 <= a < 0x148000 and a & 4 and v >> 31}
    assert not taken & {f[3] for f in FOLD}, 'something already plays on a side place'
    return out
def build(name, data):
    o = MODES[name]; m = json.load(open('recipes/ent51/mode.json'))
    assert m['stream']['src'] == 220 and m['stream']['channels'] == 6, 'ent51 stream changed'
    m['name'], m['stream']['channels'] = f'{name}: {o["what"]}, from ent51 with Creative\'s module', o['channels']
    if name == 'ent71':
        side = [['0x1435a8', '0x7000e211'], ['0x1435ac', '0x80000008'], ['0x1435b8', '0x7000e311'], ['0x1435bc', '0x80000009'],	# slots 0x6b5 / 0x6b7: lanes 226 / 227 -> sums 8 / 9
                ['0x1be200', '0x1008c0'], ['0x1be300', '0x1008c0']]								# their partner lanes, as hp's
        used = {int(w[0], 16) for c in m['controls'] for s in c.get('states', []) for w in s['writes'] if str(w[0]).startswith('0x')} | {int(a, 16) for a, _ in m['post_writes']} | {int(c[-2], 16) for c in m['capture']['ops']}
        assert not used & {int(a, 16) for a, _ in side}, 'something else writes a side lane\'s register'
        m['post_writes'] += side; controls71(m)
    out, tmp = f'firmware/xfi20k1-dsp-{name}.bin', f'firmware/{name}.json.tmp'
    json.dump(m, open(tmp, 'w'))
    try: subprocess.run([sys.executable, 'src/fw_blob.py', 'recipes/ent51/winmode_seq.txt', tmp, 'creative', out + '.tmp'], check=True, stdout=subprocess.DEVNULL)
    finally: os.remove(tmp)

    b = open(out + '.tmp', 'rb').read(); os.remove(out + '.tmp'); n = struct.unpack_from('<I', b, 8)[0]
    ops = [struct.unpack_from('<II', b, 32 + 8 * i) for i in range(n)]
    st = {a & 0xfffffff: v for a, v in ops if a >> 28 == W}
    prog = [st.get(0x80000 + 4 * i, 0) & M25 for i in range(0xd000)]
    disp, bind = derive(data, M5, prog, PC5); _, eq = derive(data, MEQ, prog, EQ)
    assert (disp, bind) == derive(data, M5, prog, PC5B), 'the 5.1 module\'s two copies are wired differently'
    # the side ports: inputs by the ports' fixed order, outputs = what the EQ reads
    for i, ch in enumerate(('FL', 'FR', 'BL', 'BR', 'FC', 'BC', 'SL', 'SR')):
        a = bind[('.input', 'InPortULO_FL')] + i; assert bind.setdefault(('.input', 'InPortULO_' + ch), a) == a, ch
    for p, q in (('LO_FL', 'FL'), ('LO_FR', 'FR'), ('LO_BL', 'BL'), ('LO_BR', 'BR'), ('LO_FC', 'C'), ('LO_BC_SL', 'SL'), ('LO_SR', 'SR'), ('LO_SUB', 'LFE')):
        for a, c in ((p, 'Input' + q), (p.replace('LO', 'MID'), 'Input2' + q)):
            if ('.input', c) in eq: assert bind.setdefault(('.output', 'OutPort' + a), eq[('.input', c)]) == eq[('.input', c)], a
    mod, syms, words, rel = dl.load_module(data, o['mod'])
    need = {(dspdump.sec_name(mod, y['sec']), y['name']) for _, y, _ in rel}; miss = [k for k in need if k[0] in ('.input', '.output') and k not in bind]
    assert not miss and {k[0] for k in need} <= {'.input', '.output', 'YGP', '.text'}, (miss, {k[0] for k in need})
    code, _ = dl.link(mod, words, rel, PC, deltas=disp, sym_bind=bind)
    assert all(st[0x80000 + 4 * (PC + i)] == 0x230000 for i in range(len(code) + 8)), 'program memory at 0x7000 is not free'
    ygp = next(s for s in mod['secs'] if s['name'] == 'YGP'); con = struct.unpack_from(f'<{ygp["vsize"]}I', data, mod['hdr'] + ygp['rptr']); y0 = 0x600 + disp['YGP']
    sec5 = dl.load_module(data, M5)[0]; y5 = next(s for s in sec5['secs'] if s['name'] == 'YGP')
    assert [st[GP(y0 + i)] for i in range(y5['vsize'])] == list(struct.unpack_from(f'<{y5["vsize"]}I', data, sec5['hdr'] + y5['rptr'])) and len(con) <= y5['vsize'], 'the 5.1 constants are not where expected'

    # the last 'add' of the 5.1 module (command 9): box word 0 = PC, then again with its list place 4 after the answer
    at = [i for i, (a, v) in enumerate(ops) if a >> 28 == W and (a & 0xfffffff) in (0x144c, 0x145c, 0x146c, 0x147c) and v & 0xffff == PC5]
    i0, i1 = at[-2:]; box = ops[i0][0] & 0xfffffff
    assert [v for _, v in ops[i0:i0 + 6]] == [PC5, 9, 0, 1, 2, 4 << 16 | PC5] and i1 == i0 + 5 and ops[i0 + 4][0] == WAITEQ << 28 | box + 12, 'the last add command looks different'
    sus = [v for a, v in ops[:i0] if a >> 28 == W and (a & 0xfffffff) in (0x1450, 0x1460, 0x1470, 0x1480) and v in (0x14, 0x15)]
    assert sus[-1] == 0x15, 'the DSP is not suspended at that command'
    last = max(i for i, (a, _) in enumerate(ops) if a >> 28 == W and GP(y0) <= a & 0xfffffff < GP(y0 + y5['vsize'])); assert last < i0, 'the constants are written after the command'
    new = [(W << 28 | 0x80000 + 4 * (PC + i), w) for i, w in enumerate(code)] + [(W << 28 | GP(y0 + i), v) for i, v in enumerate(con)]
    written = {bind[k] for k in need if k[0] == '.output'}
    new += [(W << 28 | GP(eq[('.input', c)]), 0) for c in ('InputC', 'Input2C', 'InputSL', 'InputSR', 'Input2SL', 'Input2SR') if eq[('.input', c)] not in written]
    ops[i0], ops[i1] = (ops[i0][0], PC), (ops[i1][0], 4 << 16 | PC)
    ops[i0:i0] = new
    if name == 'ent71': ops += [(W << 28 | a, v) for a, v in sides_direct(st)]
    open(out + '.tmp', 'wb').write(b[:8] + struct.pack('<I', len(ops)) + b[12:32] + b''.join(struct.pack('<II', *x) for x in ops) + b[32 + 8 * n:])
    t = f'firmware/xfi20k2-dsp-{name}.bin'
    subprocess.run([sys.executable, 'src/fw_20k1_to_20k2.py', out + '.tmp', t + '.tmp'], check=True, stdout=subprocess.DEVNULL)
    os.replace(out + '.tmp', out); os.replace(t + '.tmp', t)		# only whole files under the real names
    print(f'{name}: {o["what"]}: module {o["mod"]} linked at {PC:#x} ({len(code)} words, {sum(k[0] in (".input", ".output") for k in need)} ports), {len(new)} ops added -> {out}, {t}')

if __name__ == '__main__':
    todo = sys.argv[1:] or list(MODES)
    if set(todo) - set(MODES): sys.exit(__doc__)
    data = sysfile()
    for name in todo: build(name, data)
