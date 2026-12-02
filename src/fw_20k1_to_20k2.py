#!/usr/bin/env python3
"""fw_20k1_to_20k2.py IN.bin OUT.bin - convert an X-Fi 20K1 (XtremeGamer) Windows-mode firmware (fw_blob.py format v2) into
the X-Fi Titanium (20K2) firmware that ct_wm20k2.c loads (ctxfi/xfi20k2-dsp-<mode>.bin). build.sh / xfi_dsp_install.sh run it
on each mode's 20K1 firmware: the DSP program is the same, only the chip's address map, its card RAM controller setup, the mic
inputs, the playback/recording buffers and the output map differ - all of that is in the tables below (worked out 2026-11-27..29
from XP VM traces of the Titanium's own driver; no file of that driver is needed).

Address map (analysis/ti20k2/NOTES_221212.txt; 20K1 XP 2.30 trace vs 20K2 XP 2.17 trace, 253k matching writes):
  same offset: 0x000000-0x07ffff DSP X/Y, 0x080000-0x0bffff DSP program, 0x100000-0x11ffff GP
  -0x10000:    0x140000-0x15bfff MIXER + PARAM, 0x160000-0x16ffff, 0x198000-0x19bfff COEF, 0x1b0000-0x1bffff SRC,
               0x1c0000-0x1c4fff;  DAOIMAP 0x1c5000-0x1c5124 -> AUDIO_IO_AIM 0x1b5000 with the INDEX map AIM_MAP (milestone 2)
  DROPPED:     0x130000-0x13bfff 20K1 transport map / page tables (on the 20K2 0x130000 is the MIXER - must never be written
               with transport values), 0x1c5000-0x1c7fff 20K1 chip registers (PLL/GCTL/GPIO/I2C: the 20K2 has its own, set up
               by the plain snd_ctxfi init), every other address, and the ops BUFLO/BUFHI/DEVLO/DEVHI (20K1 transport
               buffers) and CODEC (20K1 I2C devices).
Kept: WRITE, DELAY, WAITZ, WAITEQ. The CONTROLS are translated too (same map; WRITE + TASK); of the stream description only the
playback converter word (converter | channels << 16) is kept - ct_wm20k2.c starts that stream on its own VMEM loop ('tone').
Output stays format v2 with magic 'XFIW' so the same parser applies; ct_wm20k2.c refuses any other opcode."""
import struct, sys, collections

SAME = ((0x000000, 0x080000), (0x080000, 0x0c0000), (0x100000, 0x120000))
SHIFT = ((0x140000, 0x15c000), (0x160000, 0x170000), (0x198000, 0x19c000), (0x1b0000, 0x1c0000), (0x1c0000, 0x1c5000),
         (0x1c5000, 0x1c5128))   # + DAOIMAP 0x1c5000-0x1c5124 -> 0x1b5000 (output map: same 74 entries, same list format)

# DAOIMAP / AUDIO_IO_AIM: same entry format (slot bits 0-11, next index bits 16-22) but OTHER INDICES on the 20K2 - derived from
# the 20K1 hp firmware vs the 20K2 trace's Headphones state (same slots, analysis/ti20k2/NOTES_221212.txt). The 1st test wrote
# the 20K1 table 1:1: the 20K2's DAC entries (64+) never got the DSP outputs, nobody pulled, converter 220 stood still (23:39).
AIM_MAP = {**{i: 64 + i for i in range(8)}, **{8 + i: 80 + i for i in range(8)}, **{16 + i: 112 + i for i in range(8)},
           **{24 + i: 96 + i for i in range(8)}, 32: 0, 33: 1, 48: 48, 49: 49}

def aim_op(arg, val):
    """20K1 DAOIMAP write -> (20K2 AUDIO_IO_AIM address, value) or None (an unused 20K1 entry: dropped)"""
    i = (arg - 0x1c5000) // 4
    if i not in AIM_MAP:
        return None
    nxt = (val >> 16) & 0x7f
    val = (val & ~0x7f0000) | (AIM_MAP.get(nxt, nxt) << 16)
    return 0x1b5000 + 4 * AIM_MAP[i], val

def mapaddr(a):
    # DSP port maps (2026-11-28, 20K1 XP trace vs 20K2 XP trace): 20K1 0x108000 page = maps A (0x108000), B (0x108400, 110 entries
    # type e), C (0x108800, 7 entries) + 0x108c00 (0x8000003f after C). On the 20K2: A at 0x108000 (same), B at 0x109400 (identical
    # values), C at 0x10a000, nothing for 0x108c00 (Windows goes straight on), and a 20K2-only map D at 0x108400 that the 1:1 copy
    # overwrote with B. Left 1:1 the DSP had no connection to the audio ring.
    if 0x108400 <= a < 0x108800:
        return a + 0x1000
    if 0x108800 <= a < 0x108c00:
        return a + 0x1800
    if 0x108c00 <= a < 0x109000:
        return None
    for lo, hi in SAME:
        if lo <= a < hi:
            return a
    for lo, hi in SHIFT:
        if lo <= a < hi:
            return a - 0x10000
    return None

# RECORDING (2026-11-28, Codex ~/xfi_project_codex/analysis/ti20k2/codex_port/REPORT.md Part B, checked against the hp firmware):
# (1) the mic's INPUT operands: the AMOPs feeding input converters 18-25 (slots 0x620-0x710, two per converter) read 20K1 ring
#     slots (X, bits 17:4 of the low word); the 20K2 has the ADC elsewhere - XP 2.17's own graph on the Titanium reads these
#     (22:12 trace). Replaced per slot, only where the 20K1 value is the expected one (40 writes in the hp start).
INGRESS = {0x620: (0x035, 0x065), 0x630: (0x835, 0x165), 0x640: (0x03d, 0x0e5), 0x650: (0x83d, 0x1e5),
           0x660: (0x6b5, 0x055), 0x670: (0xeb5, 0x155), 0x680: (0x6bd, 0x0d5), 0x690: (0xebd, 0x1d5),
           0x6a0: (0x735, 0x075), 0x6b0: (0xf35, 0x175), 0x6c0: (0x73d, 0x0f5), 0x6d0: (0xf3d, 0x1f5),
           0x6e0: (0x7b5, 0x045), 0x6f0: (0xfb5, 0x145), 0x700: (0x7bd, 0x0c5), 0x710: (0xfbd, 0x1c5)}
def ingress(a20k1, val):
    """a 20K1 mixer low word at an input slot with the expected X -> the 20K2 value, else None"""
    if not 0x143100 <= a20k1 < 0x143890 or a20k1 & 7:
        return None
    e = INGRESS.get((a20k1 - 0x140000) // 8)
    if not e or (val >> 4) & 0x3fff != e[0]:
        return None
    return (val & ~(0x3fff << 4)) | (e[1] << 4)
# (2) the converter address list (SRCALBA) and the recording writer's loop move from 20K1 transport addresses (0x481000 /
#     0x1b55000..0x1b56e00: on the 20K2 roots 1 and 6 = the card-RAM scratch page) into root 32 next to our playback loop
#     (ct_wm20k2.c maps it BEFORE the load): list 0x081a3000, capture loop 0x081af000..0x081b0e00 (960 frames x 2 ch S32).
VA_LIST, CAP_SA, CAP_LA = 0x081a3000, 0x081af000, 0x081b0e00
CAP_BASE = 0x1a9d00                               # converter 157 on the 20K2 (0x1a0000 + 157 * 0x100)
RELOC = {(0x1a002c, 0x481000): VA_LIST, (CAP_BASE + 0x10, 0x1b55000): CAP_SA, (CAP_BASE + 0x18, 0x1b55000): CAP_SA,
         (CAP_BASE + 0x1c, 0x1b56e00): CAP_LA}
d = open(sys.argv[1], 'rb').read()
assert d[:4] == b'XFIW'
ver, nops, nctl = struct.unpack_from('<III', d, 4)
assert ver == 2, f'format v{ver}'
p = 32
out, why = [], collections.Counter()
gctl_done = [False]
for _ in range(nops):
    w0, w1 = struct.unpack_from('<II', d, p); p += 8
    op, arg = w0 >> 28, w0 & 0x0fffffff
    if op == 2:                                   # DELAY
        out.append((w0, w1)); continue
    if op == 1 and arg == 0x1c6070:              # 20K1 GCTL (other bit layout) -> 20K2 GCTL 0x1b7090
        # The plain 20K2 init leaves GCTL with DBP (DSP bypass) = 1: the DSP runs but its outputs never reach the audio ring
        # (2026-11-28: converter pulled, outputs silent). Windows' 20K2 start writes GCTL = 0x5 (AIE | DPC, DBP 0) at 0.14 s and
        # keeps it. So: where the 20K1 firmware first puts the DSP in the path (DSP bit 0x10 set, DBP 0x20 clear), write 0x5.
        if not gctl_done[0] and (w1 & 0x10) and not (w1 & 0x20):
            out.append((1 << 28 | 0x1b7090, 0x5))
            gctl_done[0] = True
        why['20K1 GCTL write (-> 20K2 GCTL 0x5 once)'] += 1
        continue
    if op == 1 and 0x1c5000 <= arg <= 0x1c5124:  # output map: index remap (AIM_MAP)
        r = aim_op(arg, w1)
        if r is None:
            why['DAOIMAP unused entry'] += 1
        else:
            out.append((1 << 28 | r[0], r[1]))
        continue
    if op in (1, 5, 6):                           # WRITE, WAITZ, WAITEQ
        m = mapaddr(arg)
        if m is None:
            why[f'op{op} unmapped {arg >> 12 << 12:#x}' if not 0x130000 <= arg < 0x13c000 else f'op{op} 20K1 transport'] += 1
            continue
        if op == 5:                               # WAITZ reads w1 words from arg: they must all map the same way
            assert mapaddr(arg + 4 * (w1 - 1)) == m + 4 * (w1 - 1)
        # TANK (Codex, analysis/ti20k2/codex_tank/REPORT.md in ~/xfi_project_codex): Windows writes 0 to the tank requester's
        # translation refresh 0x1c110c (0x1c000c + 16 * 0x110) before each pool base (TKPB16 0x113004, TKPB32 0x113010), and
        # ORs bit 2 into TKSQ (0x11302c) after each setup (3 -> 7). Bases stay the 20K1's (0x1000 / 0x101000): ct_wm20k2.c maps
        # device 0x1000-0x201000 to card RAM.
        if op == 1:
            g = ingress(arg, w1)
            if g is not None:
                w1 = g; why['recording: mic input slot -> 20K2 ADC slot'] += 1
            if (m, w1) in RELOC:
                if m == CAP_BASE + 0x10:          # the writer's first address: fresh translations first (0x1c000c + 16 * 157)
                    out.append((1 << 28 | 0x1c09dc, 0)); why['recording: requester 157 refresh added'] += 1
                w1 = RELOC[(m, w1)]; why[f'recording: {m:#x} relocated'] += 1
        if op == 1 and m in (0x113004, 0x113010):
            out.append((1 << 28 | 0x1c110c, 0)); why['tank: requester refresh added'] += 1
        out.append((op << 28 | m, w1))
        if op == 1 and m == 0x11302c and w1 == 3:
            out.append((1 << 28 | 0x11302c, 7)); why['tank: TKSQ |= 4 added'] += 1
        continue
    why[{3: 'BUFLO', 4: 'BUFHI', 7: 'DEVLO', 8: 'DEVHI', 9: 'CODEC'}.get(op, f'op{op}')] += 1
# 20K2 PRELUDE (2026-11-28): Windows' chip setup between its PLL and the first DSP writes (22:12 trace, 0.0139-0.1404 s), minus the
# PLL (the plain init already set it). 0x1b8000-0x1b8010 is not in the Linux headers: by its pattern (config, start bit 31, poll
# until the hardware clears it) and the 20K1's SDRCTL 0x1c7000 (which our firmware writes and the converter drops), the card RAM's
# DDR controller with calibration - the plain driver never touches it, but the DSP's delay engine lives in card RAM.
# GCTL (0x1b7090) 0 -> 5 -> 4 -> 5 = Windows' (AIE | DPC, DBP 0: DSP in the audio path; the plain init leaves DBP = 1).
W, WAITEQ = 1, 6
PRELUDE = [
    (W, 0x1b8000, 0xfbe75500), (W, 0x1b8000, 0xfbe74500),          # around Windows' PLL change (bit 12 pulse)
    (W, 0x1b8010, 0x02a00404), (W, 0x1b8010, 0x00a00404),
    (W, 0x1b8008, 0x00000131), (W, 0x1b8008, 0x00000031),
    (W, 0x1b7090, 0x0), (W, 0x1b7090, 0x5), (W, 0x1b7090, 0x4), (W, 0x1b7090, 0x5),
    (W, 0x19000c, 0x1),
    (W, 0x1b8010, 0x02a00404), (W, 0x1b8000, 0x1dc7e640), (W, 0x1b8000, 0x1dc7e64c),
    (W, 0x1b8004, 0x000005e0), (W, 0x1b8008, 0x00000021), (W, 0x1b800c, 0x0), (W, 0x1b8010, 0x00a00404),
    (W, 0x1b8000, 0x9dc7e64d), (WAITEQ, 0x1b8000, 0x1dc7e64d),        # start + wait until done (Windows polled ~0.4 ms)
]
out = [(op << 28 | a, v) for op, a, v in PRELUDE] + out
src, mapent, loop_sa, cap = struct.unpack_from('<IIII', d, 16)
# stream: keep the playback converter word (converter | channels << 16); map entry / loops are 20K1 transport -> 0
# CONTROLS (2026-11-28): translated with the same map, kept in fw_blob's v2 layout (name[44], n_states word, per state label[16],
# n_ops word (bit 31 = restore), ops). Controls hold WRITE, TASK (a DSP program address - the same on both chips) and DELAY.
ctl_bytes, ctl_why, ctl_ops = b'', collections.Counter(), 0
for _ in range(nctl):
    name = d[p:p + 44]; nst, = struct.unpack_from('<I', d, p + 44); p += 48
    blob = name + struct.pack('<I', nst)
    for _ in range(nst & 0xffff):
        label = d[p:p + 16]; nw, = struct.unpack_from('<I', d, p + 16); p += 20
        ops = []
        for _ in range(nw & 0x7fffffff):
            w0, w1 = struct.unpack_from('<II', d, p); p += 8
            op, arg = w0 >> 28, w0 & 0x0fffffff
            if op == 10:                          # TASK
                ops.append((w0, w1)); continue
            if op == 2:                           # DELAY (2026-11-29, ent51): Bass Redirection's pauses between the fades and
                ops.append((w0, w1)); continue    # the filter change; ct_w2fx.c's writers skip every non-WRITE op
            if op == 1 and 0x1c5000 <= arg <= 0x1c5124:
                r = aim_op(arg, w1)
                if r: ops.append((1 << 28 | r[0], r[1]))
                else: ctl_why['DAOIMAP unused'] += 1
                continue
            m = mapaddr(arg) if op == 1 else None
            if m is None:
                ctl_why[f'op{op} {arg >> 12 << 12:#x}'] += 1; continue
            ops.append((1 << 28 | m, w1))
        ctl_ops += len(ops)
        blob += label + struct.pack('<I', (nw & 0x80000000) | len(ops)) + b''.join(struct.pack('<II', a, b) for a, b in ops)
    ctl_bytes += blob
assert p == len(d), f'trailing bytes: {len(d) - p}'
# capture word (+0x1c, converter | channels << 16, 0 = none) kept: the hp firmware's writer 157, 2 ch (ct_wm20k2.c / ct_w2rec.c)
assert why['recording: mic input slot -> 20K2 ADC slot'] == 40 and why['recording: requester 157 refresh added'] == 1, why
assert all(why[f'recording: {a:#x} relocated'] for a, _ in RELOC), why
hdr = b'XFIW' + struct.pack('<III', 2, len(out), nctl) + struct.pack('<IIII', src, 0, 0, cap)
open(sys.argv[2], 'wb').write(hdr + b''.join(struct.pack('<II', a, b) for a, b in out) + ctl_bytes)
print(f"controls: {nctl} translated, {ctl_ops} ops kept, dropped: {dict(ctl_why) or 'none'}")
kinds = collections.Counter({1: 'WRITE', 2: 'DELAY', 5: 'WAITZ', 6: 'WAITEQ'}[a >> 28] for a, _ in out)
print(f"{sys.argv[1]}: {nops} ops -> {sys.argv[2]}: {len(out)} ops {dict(kinds)}, {nctl} controls (translated below)")
print("dropped:", ", ".join(f"{k}: {n}" for k, n in why.most_common()))
delay = sum(b for a, b in out if a >> 28 == 2 and not (a & 1)) / 1e6
print(f"pauses in the file: {sum(b for a, b in out if a >> 28 == 2) / 1e6:.2f} s (setup-only replay skips most)")
