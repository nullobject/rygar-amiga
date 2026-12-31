#!/usr/bin/env python3
"""The sounds for audio.c: the FM instruments as waves and volume tables, the samples, the tracks.

usage: sounds.py romdir outdir      -> outdir/sound_data.c, outdir/sound_chip.bin

The waves and samples go where the Z80 program was: after the translation nobody reads it,
and it is in chip memory. sound_chip.bin has them as pieces: address, length (4 bytes each), data.
Each instrument is played by the model of the arcade's chip at the pitch it is used most at.
"""
import collections, ctypes as C, multiprocessing, os, struct, sys
import numpy as np
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools')]
import program, rygar_emu, sound

PAL = 3546895
FRAME = int(sound.RATE / 50)
SONG, SONG_END = 0x600, 0x1a25
INSTRUMENTS = 32
SILENT = 80
HEADROOM = 1      # the arcade's tracks are quiet: only effects reach Paula's limit. Steps of 0.75 dB
MULT = [.5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15]
# read as data, or too near to such a place
KEEP = [(0, 0x100), (0x2291, 0x2298), (0x6260, 0x6290)]


def notes_of(a):
    """the notes of one sound: (key_on: [(instrument, fnum, block)], all_notes: [(instrument, fnum, block)])"""
    romdir, c = a
    b = sound.Board(romdir); w = lambda a: b.rom[a] | b.rom[a + 1] << 8
    table = {}
    for i in range(INSTRUMENTS):
        k = b.rom[w(0x660 + 2 * i):][:9]; table.setdefault((k[0], k[1], k[4], k[5], k[8]), i)
    b.command(c); b.run(30 if c >= 0x30 else 5)
    r, on, out, all_n, tick = [0] * 256, set(), [], [], 0
    for t, a, v in b.log():
        if a == 4: tick = t; continue
        r[a] = v
        # an instrument may be written after its note in the same tick
        if all_n and all_n[-1][0] == tick:
            for k_idx in range(len(all_n) - 1, -1, -1):
                if all_n[k_idx][0] != tick: break
                ch = all_n[k_idx][1]; o = ch // 3 * 8 + ch % 3
                key = (r[0x20 + o], r[0x23 + o], r[0x60 + o], r[0x63 + o], r[0xc0 + ch])
                if key in table: all_n[k_idx] = (tick, ch, table[key], all_n[k_idx][3], all_n[k_idx][4])
        if 0xb0 <= a < 0xb9:
            ch = a - 0xb0; o = ch // 3 * 8 + ch % 3
            key = (r[0x20 + o], r[0x23 + o], r[0x60 + o], r[0x63 + o], r[0xc0 + ch])
            if v & 32:
                fnum, blk = r[0xa0 + ch] | (v & 3) << 8, v >> 2 & 7
                if key in table:
                    all_n.append((tick, ch, table[key], fnum, blk))
                    if ch not in on: out.append((table[key], fnum, blk))
                else:
                    all_n.append((tick, ch, -1, fnum, blk))
            (on.add if v & 32 else on.discard)(ch)
    return out, [(i, f, blk) for _, _, i, f, blk in all_n if i >= 0]


def notes_used(romdir):
    """(instrument -> Counter of key-on (fnum, block), instrument -> (min_hz, max_hz) incl. legato)"""
    used, span = collections.defaultdict(collections.Counter), {}
    sound.lib()
    with multiprocessing.Pool() as p:
        for n, all_n in p.imap_unordered(notes_of, [(romdir, c) for c in range(0x3b, 0, -1)]):
            for i, f, b in n: used[i][f, b] += 1
            for i, f, b in all_n:
                h = hz(f, b); lo, hi = span.get(i, (h, h))
                span[i] = (min(lo, h), max(hi, h))
    return used, span


def hz(fnum, block): return fnum * 2. ** (block - 20) * sound.RATE


def one_note(L, regs, fnum, block, n, off=-1):
    out, env = np.zeros(n, np.float32), np.zeros((n, 2), np.int16)
    L.snd_note(bytes(regs), fnum, block, off, out.ctypes.data_as(C.c_void_p), env.ctypes.data_as(C.c_void_p), n)
    return out, env


def resample(x, n):
    """one cycle of a periodic wave with n points, without what they can't hold"""
    f = np.fft.rfft(x)[:n // 2]; f[0] = 0
    f = np.concatenate((f, np.zeros(n // 2 + 1 - len(f))))
    return np.fft.irfft(f, n) * n / len(x)


def instrument(L, regs, used, span=None):
    """-> dict(cycles per wave unit, frequency ratio, stages: [(frame, wave)], env, release)"""
    notes = used or collections.Counter({(0x183, 3): 1})
    order = sorted(notes.elements(), key=lambda n: hz(*n)); fnum, block = order[len(order) // 2]
    lo_hz = min(hz(*order[0]), span[0]) if span else hz(*order[0])
    top = max(hz(*order[-1]), span[1]) if span else hz(*order[-1])
    n = 100 * FRAME
    x, env = one_note(L, regs, fnum, block, n)
    f = hz(fnum, block); mm, mc = MULT[regs[0] & 15], MULT[regs[1] & 15]
    unit = next(u for u in (15, 12, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, .5) if mm / u % 1 == 0 and mc / u % 1 == 0)
    add = regs[8] & 1; fb = regs[8] >> 1 & 7
    # by frame: the loudest moment of the first, then the middle of each
    at = np.concatenate(([np.argmin(env[:FRAME, 1])], np.arange(1, 100) * FRAME + FRAME // 2))
    e = env[at] * .1875                                            # dB
    loud = np.minimum(e[:, 0], e[:, 1]) if add else e[:, 1]
    steps = np.minimum(np.round(loud / .75), SILENT).astype(int)
    # feedback can turn the modulator into noise, no two cycles the same: that needs a long wave
    period = sound.RATE / (f * unit); k = int(min(max(4 * period, 2 * FRAME), n / 3)); lag = int(round(period))
    p, q = x[lag:lag + k], x[2 * lag:2 * lag + k]
    noisy = bool(fb >= 4 and (p * q).sum() < .8 * np.sqrt((p * p).sum() * (q * q).sum()))
    # pure aperiodic white noise: shuffle random 512-byte windows in VBlank so it never loops rhythmically
    white = False
    if noisy and fb == 7 and not add:
        seg = x[at[int(np.argmin(steps))]:][:4096]
        if len(seg) < 4096: seg = x[-4096:]
        s0 = seg - seg.mean()
        ac = np.correlate(s0, s0, 'full')[len(s0) - 1:]
        white = bool(ac[20:2000].max() < .2 * (ac[0] + 1e-9))
    # release: how fast it really fades when let go soon after the loudest moment
    off = int(at[int(np.argmin(steps))]) + 2 * FRAME
    y = one_note(L, regs, fnum, block, off + 25 * FRAME, off)[0][off:].reshape(25, -1)
    d = 20 * np.log10(np.sqrt((y ** 2).mean(1)) + 1e-6); d = d[:max(2, int((d > d[0] - 40).sum()))]
    per_frame = (d[0] - d[-1]) / (len(d) - 1) / .75 * 8
    no_rel = (regs[7] & 15) == 0 and (not add or (regs[6] & 15) == 0)
    release = 0 if no_rel else int(np.clip(round(per_frame), 0, 255))
    # the table ends when nothing changes any more
    end = 100
    while end > 1 and steps[end - 1] == steps[end - 2]: end -= 1
    if white and release < 16:
        # sustained white noise (waterfall): boot-filled 8 KB white noise buffer at 28.6 kHz (0 CPU, 0 chip ROM)
        sr = PAL / 124.0
        mn = int(steps.min())
        loud_i = [i for i in range(100) if steps[i] <= mn + 2]
        a = int(min(max(at[loud_i[0]], 0), n - 16384))
        seg = x[a:] * 10 ** (env[a:, 1] * .1875 / 20)
        ref_rms = float(np.sqrt(np.mean(seg ** 2) * min(1.0, sr / sound.RATE)))
        # uniform signed bytes have RMS = 1/sqrt(3) = 0.5774 full-scale
        return dict(unit=unit, cycles=1, size=8192, chunk=8192, levels=1, from_=[0], waves=[], env=steps[:end], release=release, f=f, noisy=True, noise=1, sr=sr, osc=None, white_rms=ref_rms)
    cycles = max(1, round(512 * f * unit / 14000)) if noisy else 1
    def cut(fr):
        """the wave at a frame: some cycles of the note itself, its volume taken out"""
        a = int(min(max(at[fr] - period * cycles / 2, 0), n - period * cycles - 2))
        m = max(64, int(period * cycles)); t = a + np.arange(m) * period * cycles / m
        g = np.interp(t, np.arange(n), x * 10 ** ((env[:, 1] if not add else env.min(1)) * .1875 / 20))
        return g
    def spectrum(g):
        s = np.abs(np.fft.rfft(g))[1:33]; return s / (np.linalg.norm(s) + 1e-9)
    alive = [i for i in range(100) if steps[i] < 60]
    last = max(alive) if alive else 0
    # slow-attack instruments are near-silent at frame 0: cut stage 0 once the envelope is audible
    mn = int(steps.min())
    audible = next((i for i in range(100) if steps[i] <= mn + 12), int(np.argmin(steps)))
    stages, cut_at = [0], [audible if steps[0] > mn + 20 else 0]
    if not noisy:
        for i in range(cut_at[0] + 1, last + 1):
            if len(stages) < 4 and np.linalg.norm(spectrum(cut(i)) - spectrum(cut(cut_at[-1]))) > .28 * (1 + .25 * len(stages)):
                stages.append(i); cut_at.append(i)
    waves = [cut(int(np.argmin(steps)) if noisy else i) for i in cut_at]
    # samples in a wave: about 12000 a second at the usual note, 28000 at most for the highest;
    # single-stage deep-bass instruments go up to 512 samples so low notes stay above ~9 kHz without aliasing
    max_sz = 512 if (not noisy and len(waves) == 1 and lo_hz * unit < 25 and 512 * top * unit <= 28000) else 128
    size = 512 if noisy else 16
    while not noisy and size < max_sz and size * lo_hz * unit < 11000: size *= 2
    levels = 1
    while size * top * unit / cycles / 2 ** (levels - 1) > 28000 and size >> levels >= 8: levels += 1
    osc = (regs[0], regs[1], regs[2], regs[3], regs[8], size, levels) if (not noisy and len(waves) == 1 and size >= 256) else None
    return dict(unit=unit, cycles=cycles, size=size, chunk=size, levels=levels, from_=stages, waves=waves, env=steps[:end], release=release, f=f, noisy=noisy, noise=0, sr=None, osc=osc, white_rms=None)


def holes(romdir):
    """what the Z80 code leaves free, in the engine's addresses"""
    p = program.Program(romdir)
    # game_start in rt.s writes a 2-byte offset at each jump_table address (rounded up to even)
    jumps = {(t + 1) & 0xfffe for t in p.jump_targets()}
    keep = list(KEEP) + [(a, a + 2) for a in sorted(jumps)]
    segs = []
    for a, b in p.ranges():
        if a >= 0xc000: continue
        for c, d in ((a, min(b, 0x8000)), (max(a, 0x8000), b)):          # not next to each other on the Amiga
            if c < d: segs.append((c, d))
    for k0, k1 in keep:
        nxt = []
        for c, d in segs:
            if c >= k1 or d <= k0: nxt.append((c, d))
            else:
                if c < k0: nxt.append((c, k0))
                if d > k1: nxt.append((k1, d))
        segs = nxt
    out = []
    for c, d in segs:
        c += c & 1; d -= d & 1
        if d - c >= 16: out.append([0x30000 + ((c ^ 0x8000) - 0x8000), d - c])
    return out


def adpcm(L, data, a, b):
    """the clip between two bytes of the ROM, DC-blocked (MSM5205 drifts without a coupling capacitor)"""
    L.adpcm_reset()
    x = np.array([L.adpcm(d >> s & 15) for d in data[a:b] for s in (4, 0)], float) / 2048
    y = np.zeros_like(x)
    for i in range(1, len(x)): y[i] = x[i] - x[i - 1] + .995 * y[i - 1]
    return y


def main():
    romdir, out = sys.argv[1:3]
    R = rygar_emu.load_roms(romdir); rom = R['snd']; L = sound.lib()
    w = lambda a: rom[a] | rom[a + 1] << 8
    used, span = notes_used(romdir)
    ins = [instrument(L, rom[w(0x660 + 2 * i):w(0x660 + 2 * i) + 9], used.get(i), span.get(i)) for i in range(INSTRUMENTS)]
    free = holes(romdir); chip = []
    def put(data, a):
        chip.append((a, bytes(data)))
    def place(data):
        """into the smallest hole that takes it"""
        h = min((h for h in free if h[1] >= len(data)), key=lambda h: h[1])
        put(data, h[0]); a = h[0]; h[0] += len(data); h[1] -= len(data)
        return a
    s8 = lambda x: np.clip(np.round(x), -127, 127).astype(np.int8).tobytes()
    c = ['#ifdef HOST\n#include "host.h"\n#else\n#include "hw.h"\n#endif\n#include "audio.h"']
    # the long waves first, then the samples: both need the larger holes
    gain = [127.0 if q['noise'] else 127 / max(np.abs(x).max() for x in q['waves']) for q in ins]
    waves = lambda i, q: [place(s8(resample(x, q['size'] >> l) * gain[i])) for x in q['waves'] for l in range(q['levels'])]
    at, shared = {}, {}
    for i, q in sorted(((i, q) for i, q in enumerate(ins) if (q['noisy'] or q['size'] >= 256) and not q['noise']), key=lambda x: -x[1]['size']):
        if q['osc'] is not None and q['osc'] in shared:
            at[i] = shared[q['osc']]
            continue
        at[i] = waves(i, q)
        if q['osc'] is not None:
            shared[q['osc']] = at[i]
    for i, q in enumerate(ins):
        if q['noise']: at[i] = []
    # the samples: pieces of 340 bytes or more last two frames
    clips = [(0, 0x600), (0x600, 0xc00), (0x1a00, 0x4000)]; pieces, samples = [], []
    for a, b in clips:
        x = adpcm(L, R['adpcm'], a, b)
        loud = np.convolve(np.abs(x), np.ones(200) / 200, 'same'); n = min(len(x), int(np.nonzero(loud > .06 * loud.max())[0].max()) + 200)
        # plan the pieces before cutting: a piece under 340 bytes would end before the vertical blank has
        # named the one after it, and play twice. An end that the holes cannot take that way is made
        # longer, to two such pieces, or else left off
        n &= ~1
        while True:
            room, plan, left = [h[1] for h in free], [], n
            while left:
                i = max(range(len(room)), key=lambda i: room[i]); m = min(room[i], left)
                if 0 < left - m < 340: m = left - 340
                if m < 340: break
                i = min((i for i in range(len(room)) if room[i] >= m), key=lambda i: room[i])  # the waves want the large ones too
                plan.append((i, m)); room[i] -= m; left -= m
            if not left: break
            if left < 340 or sorted(room)[-2] < 340: n -= left
            else: n += 680 - left
        x = np.concatenate([x, np.zeros(680)])[:n]; x[-400:] *= np.linspace(1, 0, 400); x = s8(x / np.abs(x).max() * 127); p, first = 0, len(pieces)
        for i, n in plan:
            h = free[i]; put(x[p:p + n], h[0]); pieces.append((h[0], n // 2)); h[0] += n; h[1] -= n; p += n
        assert all(n >= 340 for i, n in plan)
        samples.append((first, len(pieces) - first))
        print('sample %04x: %d bytes in %d pieces' % (a, len(x), len(pieces) - first))
    at.update({i: waves(i, q) for i, q in enumerate(ins) if i not in at})
    silence = place(bytes(2)); wave_at, structs, envs = [], [], {}
    for i, q in enumerate(ins):
        first, g = len(wave_at), gain[i]
        wave_at += at[i]
        # the volume that scaling the wave to 127 takes away: a full operator is 1
        fix = (round(20 * np.log10((1 / np.sqrt(3)) / q['white_rms']) / .75) if q['noise'] else round(-20 * np.log10(127 / g) / .75)) + HEADROOM
        env = np.clip(q['env'] + fix, 0, SILENT)
        fr = (q['from_'] + [0] * 4)[:4]
        scale = round(4096 * 64 * q['f'] / q['sr']) if q['sr'] else round(4096 * 64 * q['cycles'] / (q['size'] * q['unit']))
        assert scale < 65536, i
        # the envelopes go to the holes too, after all that is played from them: the program has no room
        key = bytes(int(e) for e in env); key += bytes(len(key) & 1)
        if key not in envs: envs[key] = place(key)
        structs.append('{%d, %d, %d, %d, %d, %d, %d, %d, %#x, {%s}}' % (scale, q['chunk'] // 2, q['levels'], max(1, len(q['waves'])), first, len(env), q['release'], q['noise'], envs[key], ','.join(map(str, fr))))
        tag = ', white(8KB)' if q['noise'] else ', noise' if q['noisy'] else ''
        print('%2d: %5.0f Hz x %-3g %4d samples, %d levels, stages at %s, %2d frames, release %d%s' % (i, q['f'], q['unit'], q['size'], q['levels'], q['from_'], len(env), q['release'], tag))
    assert len(wave_at) < 256
    c.append('const struct instrument instruments[] = {\n  %s};' % ',\n  '.join(structs))
    c.append('const u32 wave_at[] = {%s};' % ','.join(map(hex, wave_at)))
    c.append('const u32 silence = %#x;' % silence)
    c.append('const struct piece pieces[] = {%s};' % ','.join('{%#x, %d}' % p for p in pieces))
    c.append('const struct sample samples[] = {%s};' % ','.join('{%d, %d}' % s for s in samples))
    fn = [w(0x600 + 2 * i) for i in range(12)]
    c.append('const u16 semitone[12] = {%s};' % ','.join(str(round(PAL / 64 / (((n & 0x3ff) * 2. ** ((n >> 10 & 7) - 20)) * sound.RATE) * 16)) for n in fn))
    c.append('const u8 volume[] = {%s};' % ','.join(str(round(64 * 10 ** (-.75 * a / 20))) for a in range(SILENT + 1)))
    c.append('const u8 song[] = {%s};' % ','.join(map(str, rom[SONG:SONG_END])))
    open(out + '/sound_data.c', 'w').write('\n'.join(c) + '\n')
    open(out + '/sound_chip.bin', 'wb').write(b''.join(struct.pack('>II', a, len(d)) + d for a, d in chip))
    print('waves: %d bytes; left of the holes: %d, the largest %d' % (sum(len(d) for a, d in chip) - sum(p[1] * 2 for p in pieces), sum(h[1] for h in free), max(h[1] for h in free)))


if __name__ == '__main__': main()
