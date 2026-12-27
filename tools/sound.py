#!/usr/bin/env python3
"""Rygar's sound board: plays sound commands as the arcade does.

usage: sound.py romdir command[,command...] seconds out.wav       (commands in hex)

Board runs the sound Z80's own program on models of its chips, see sound_core.c.
"""
import ctypes as C, os, subprocess, sys, wave
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rygar_emu

RATE = 4e6 / 72
HERE = os.path.dirname(os.path.abspath(__file__))


def lib():
    out, src = os.path.join(rygar_emu.ROOT, 'out', 'sound_core.so'), os.path.join(HERE, 'sound_core.c')
    if not os.path.exists(out) or os.path.getmtime(out) < os.path.getmtime(src):
        os.makedirs(os.path.dirname(out), exist_ok=True)
        subprocess.check_call(['gcc', '-O2', '-shared', '-fPIC', '-I', HERE, '-o', out, src, '-lm'])
    return C.CDLL(out)


class Board:
    def __init__(self, romdir):
        r = rygar_emu.load_roms(romdir)
        self.rom, self.pcm, self.lib = r['snd'], r['adpcm'], lib()
        self.reset()

    def reset(self):
        self.lib.snd_init(self.rom, self.pcm)
        self.run(.05)

    def command(self, c): self.lib.snd_command(c)

    def run(self, seconds):
        out = np.zeros(int(seconds * RATE), np.float32)
        self.lib.snd_run(out.ctypes.data_as(C.c_void_p), len(out))
        return out

    def log(self):
        """register writes: (tick, register, value)"""
        n = C.c_uint32.in_dll(self.lib, 'log_count').value
        b = np.ctypeslib.as_array((C.c_uint8 * (4 << 20)).in_dll(self.lib, 'reg_log')).reshape(-1, 4)[:n]
        return [(int(a) | int(b_) << 8, int(c), int(d)) for a, b_, c, d in b]


def save(name, x, rate):
    with wave.open(name, 'wb') as w:
        w.setparams((1 if x.ndim == 1 else x.shape[1], 2, int(rate), 0, 'NONE', ''))
        w.writeframes((np.clip(x, -1, 1) * 32767).astype('<i2').tobytes())


def main():
    b = Board(sys.argv[1]); s = []
    for c in sys.argv[2].split(','): b.command(int(c, 16)); s.append(b.run(.02))
    save(sys.argv[4], np.concatenate(s + [b.run(float(sys.argv[3]))]), RATE)


if __name__ == '__main__': main()
