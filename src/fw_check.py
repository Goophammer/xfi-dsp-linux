#!/usr/bin/env python3
"""fw_check.py FILE... - is this a whole DSP firmware file, as the driver wants it? Used by the installer before it replaces anything.

The same rules as the driver's own check (ct_wm20k2.c, ct_w2fx.c parse(), ct_winmode.c): XFIW version 2, every operation the header announces, then every control with
all its states and their operations, and nothing left over. Prints what is wrong; exit code 1 if anything is."""
import struct, sys

MAX_CTL, MAX_ENUM, MAX_STATES = 64, 64, 512

def check(d):
    """None if d is whole, else what is wrong"""
    if len(d) < 32 or d[:4] != b'XFIW': return 'not a DSP firmware file'
    ver, n, nctl = struct.unpack_from('<III', d, 4)
    if ver != 2: return f'version {ver}, the driver wants 2'
    p = 32 + 8 * n
    if n < 100000 or p > len(d): return f'cut short or empty ({n} operations announced)'
    if not 0 < nctl <= MAX_CTL: return f'{nctl} controls'
    for i in range(nctl):
        if p + 48 > len(d): return f'cut short in control {i + 1} of {nctl}'
        w, = struct.unpack_from('<I', d, p + 44); states, default = w & 0xffff, w >> 16 & 0x7fff; p += 48
        if not 0 < states <= (MAX_STATES if w >> 31 else MAX_ENUM) or default >= states: return f'control {i + 1} is damaged'
        for _ in range(states):
            if p + 20 > len(d): return f'cut short in control {i + 1} of {nctl}'
            p += 20 + 8 * (struct.unpack_from('<I', d, p + 16)[0] & 0x7fffffff)
            if p > len(d): return f'cut short in control {i + 1} of {nctl}'
    return None if p == len(d) else f'{len(d) - p} bytes too many'

if __name__ == '__main__':
    bad = 0
    for f in sys.argv[1:]:
        try: why = check(open(f, 'rb').read())
        except OSError as e: why = e.strerror
        if why: print(f'{f}: {why}'); bad = 1
    sys.exit(bad or len(sys.argv) < 2)
