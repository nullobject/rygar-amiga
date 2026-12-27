#!/usr/bin/env python3
"""Compares the Amiga's sound (src/audio.c, run on this machine) with the arcade's.

usage: checksound.py romdir                       every sound: the same notes at the same ticks?
       checksound.py romdir sound[,sound] seconds out     out-arcade.wav, out-amiga.wav
"""
import ctypes as C, os, struct, subprocess, sys
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, '../../tools')]
import sound

A = os.path.join(HERE, '..')


class Amiga:
    def __init__(self):
        so = A + '/build/host.so'
        subprocess.check_call(['gcc', '-O1', '-Wall', '-shared', '-fPIC', '-DHOST', '-I', A + '/host', '-I', A + '/src', '-o', so, A + '/host/host.c'])
        self.lib = C.CDLL(so); d = open(A + '/build/sound_chip.bin', 'rb').read(); p = 0
        while p < len(d):
            a, n = struct.unpack('>II', d[p:p + 8]); self.lib.host_mem(a, d[p + 8:p + 8 + n], n); p += 8 + n
        self.lib.host_init()
        self.bad, self.voices = 0, []

    def reset(self): self.lib.host_init()
    def command(self, c): self.lib.audio_command(c)

    def ticks(self, n):
        out, b = [], (C.c_uint8 * 4 * 16)()
        for t in range(n):
            for k in range(self.lib.host_tick(b)): out.append((t,) + tuple(b[k]))
        return out

    def run(self, seconds):
        x = np.zeros((int(seconds * 50), 882, 2), np.float32); u = (C.c_uint8 * 4)()
        for f in x: self.bad += self.lib.host_frame(f.ctypes.data_as(C.c_void_p), 882, u); self.voices.append(tuple(u))
        return x.reshape(-1, 2)


def arcade_events(b, c, seconds):
    """what the arcade's program does with a sound: (tick, channel, 1 on/0 off/2 new note, instrument, note)"""
    w = lambda a: b.rom[a] | b.rom[a + 1] << 8
    fn = {w(0x600 + 2 * i) & 0x3ff: i for i in range(12)}
    b.reset(); b.command(c); b.run(seconds)
    r, on, out, tick = [0] * 256, {}, [], 0
    def instrument(ch):
        o = ch // 3 * 8 + ch % 3
        return r[0x20 + o], r[0x23 + o], r[0x60 + o], r[0x63 + o], r[0xc0 + ch]
    for t, a, v in b.log():
        if a == 4: tick = t; continue
        r[a] = v
        if out and out[-1][0] == tick:           # an instrument may come after the note, in the same tick
            for i, e in enumerate(out):
                if e[0] == tick and e[2] == 1: out[i] = e[:3] + (instrument(e[1]),) + e[4:]
        if 0xb0 <= a < 0xb9:
            ch = a - 0xb0; note = (v >> 2 & 7) * 12 + fn.get(r[0xa0 + ch] | (v & 3) << 8, -99)
            if v & 32:
                k = on.get(ch); on[ch] = note
                if k is None: out.append((tick, ch, 1, instrument(ch), note))
                elif k != note: out.append((tick, ch, 2, None, note))
            elif ch in on: del on[ch]; out.append((tick, ch, 0, None, 0))
    return out


def main():
    b, m = sound.Board(sys.argv[1]), Amiga()
    if len(sys.argv) > 2:
        s, sec, name = [int(c, 16) for c in sys.argv[2].split(',')], float(sys.argv[3]), sys.argv[4]
        x, y = [], []
        for c in s:
            b.command(c); m.command(c)
            x.append(b.run(sec / len(s))); y.append(m.run(sec / len(s)))
        sound.save(name + '-arcade.wav', np.concatenate(x), sound.RATE); sound.save(name + '-amiga.wav', np.concatenate(y), 44100)
        print('bad accesses', m.bad); return
    w = lambda a: b.rom[a] | b.rom[a + 1] << 8
    key = lambda i: tuple(b.rom[w(0x660 + 2 * i) + k] for k in (0, 1, 4, 5, 8))
    good = total = 0
    for c in range(1, 0x3c):
        sec = 40 if c >= 0x30 else 6
        want = arcade_events(b, c, sec); m.reset(); m.command(c); got = m.ticks(int(sec * 121) - 5)
        if want: d = want[0][0] - (got[0][0] if got else 0); want = [(t - d,) + x for t, *x in want for x in [tuple(x)]]
        # an off and on in the same tick is a new note
        merged = []
        for e in want:
            if e[2] == 1 and merged:
                merged = merged[:-1] if merged[-1][:3] == (e[0], e[1], 0) else merged
            merged.append(e)
        want = sorted((e[0], e[1], e[2], e[3] if e[2] == 1 else 0, e[4] & 127) for e in merged)
        got = sorted((t, ch, k, key(i & 31) if k == 1 else 0, n) for t, ch, k, i, n in got)
        end = min(want[-1][0] if want else 0, got[-1][0] if got else 0) if want and got else 0
        want, got = [e for e in want if e[0] < end or not end], [e for e in got if e[0] < end or not end]
        same = want == got; good += same; total += 1
        if not same:
            k = next((k for k, (x, y) in enumerate(zip(want, got)) if x != y), min(len(want), len(got)))
            print('%02x: %d events, ours %d; first difference: arcade %s, ours %s' % (c, len(want), len(got), want[k:k + 2], got[k:k + 2]))
    print('%d of %d sounds play the same notes at the same ticks' % (good, total))
    if good != total: raise SystemExit(1)
    # Also exercise Paula frame rendering across overlapping BGM, SFX, mode flags, stop, and ADPCM samples.
    m.reset(); m.bad = 0
    for cmds, sec in (([0x30, 0x02, 0x05, 0x08], 3.0), ([0x32, 0x33], 4.0), ([0x37, 0x26, 0x27], 2.0), ([0xf8, 0x02, 0x10, 0x00], 2.0)):
        for c in cmds:
            m.command(c); m.run(0.2)
        m.run(sec)
    if m.bad:
        print('Paula host_frame reported %d bad DMA accesses' % m.bad)
        raise SystemExit(1)
    # Verify sample completion acknowledges INTREQ cleanly on the frame voices[v] transitions to quiet
    m.reset(); m.voices.clear(); m.command(0x08)
    regs = (C.c_uint16 * 256).in_dll(m.lib, 'regs')
    sample_v, acked = None, False
    for _ in range(150):
        m.run(0.02)
        u = m.voices[-1]
        if sample_v is None:
            for v, ch in enumerate(u):
                if ch == 200: sample_v = v
        elif u[sample_v] != 200:
            acked = bool(regs[0x9c >> 1] & (0x80 << sample_v))
            break
    if sample_v is None or not acked:
        print('sample completion did not acknowledge Paula INTREQ (voice=%s, acked=%s)' % (sample_v, acked))
        raise SystemExit(1)
    print('Paula host_frame: 0 bad DMA accesses, clean sample INTREQ ack')


if __name__ == '__main__': main()
