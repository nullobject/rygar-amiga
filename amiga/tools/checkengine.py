#!/usr/bin/env python3
"""End-to-end checks on the simulated Amiga (sim.py): chip RAM sound integrity, cycle-accurate Paula sample
playback, options screen round-trip, and title -> story -> stage 1 transitions and fanfare.

usage: checkengine.py romdir
"""
import os, re, struct, sys
sys.path[:0] = [os.path.dirname(os.path.abspath(__file__))]
import sim

BUILD = sim.BUILD


class PaulaSim(sim.Sim):
    """sim.Sim with cycle-accurate Paula audio DMA (2 CPU cycles = 1 color clock)"""
    def __init__(self, romdir):
        super().__init__(romdir)
        self.intreq = self.dmacon = 0
        self.paula = [{'lc': 0, 'len': 1, 'per': 400, 'vol': 0, 'at': 0, 'left': 0, 'clk': 0.0, 'on': False} for _ in range(4)]
        self.record, self.pcm, self.reloads = False, [], []

    def read(self, r):
        return self.intreq if r == 0x1e else super().read(r)

    def write(self, r, v):
        super().write(r, v)
        if r == 0x9c:
            if v & 0x8000: self.intreq |= v & 0x7fff
            else: self.intreq &= ~(v & 0x7fff)
        elif r == 0x96:
            if v & 0x8000: self.dmacon |= v & 0x7fff
            else: self.dmacon &= ~(v & 0x7fff)
            for ch, p in enumerate(self.paula):
                now = bool((self.dmacon & 0x200) and (self.dmacon & (1 << ch)))
                if now and not p['on']: self.reload(ch, 'DMA_ON')
                p['on'] = now
        elif 0xa0 <= r < 0xe0:
            p, o = self.paula[(r - 0xa0) >> 4], r & 15
            if o == 0: p['lc'] = (p['lc'] & 0xffff) | ((v & 0x1f) << 16)
            elif o == 2: p['lc'] = (p['lc'] & 0x1f0000) | (v & 0xfffe)
            elif o == 4: p['len'] = v or 65536
            elif o == 6: p['per'] = v or 65536
            elif o == 8: p['vol'] = min(v & 127, 64)

    def reload(self, ch, why):
        p = self.paula[ch]
        p['at'], p['left'] = p['lc'], p['len'] * 2
        self.intreq |= 0x80 << ch
        if self.record and p['per'] == 426 and p['vol'] > 0:
            self.reloads.append((self.cycles + self.at, why, ch, p['at'], p['left']))

    def run_exact(self, frames):
        for _ in range(frames):
            self.at = 0
            while self.at < sim.FRAME:
                c = self.cpu.execute(32).cycles
                cclks = c / 2.0
                for ch, p in enumerate(self.paula):
                    if not p['on']: continue
                    p['clk'] += cclks
                    while p['clk'] >= p['per']:
                        p['clk'] -= p['per']
                        if p['left'] <= 0: self.reload(ch, 'END')
                        if self.record and p['per'] == 426 and p['vol'] > 0:
                            self.pcm.append(self.mem.r8(p['at']))
                        p['at'] += 1; p['left'] -= 1
                        if p['left'] <= 0: self.reload(ch, 'WRAP')
                self.busy = max(0, self.busy - c / 4)
                self.at += c
            self.cycles += sim.FRAME
            self.vblank()


def text_str(s):
    return ''.join(chr(b) if 32 <= b < 127 else ' ' for b in s.z80(0xd000, 1024))


def sound_chunks():
    d, p, out = open(BUILD + '/sound_chip.bin', 'rb').read(), 0, []
    while p < len(d):
        a, n = struct.unpack('>II', d[p:p + 8])
        out.append((a, d[p + 8:p + 8 + n])); p += 8 + n
    return out


def sample_pieces(index):
    t = open(BUILD + '/sound_data.c').read()
    ps = [(int(a, 0), int(w) * 2) for a, w in re.findall(r'\{(0x[0-9a-fA-F]+), (\d+)\}', re.search(r'pieces\[\] = \{(.*?)\};', t, re.S)[1])]
    ss = [(int(a), int(b)) for a, b in re.findall(r'\{(\d+), (\d+)\}', re.search(r'samples\[\] = \{(.*?)\};', t, re.S)[1])]
    f, c = ss[index]
    return ps[f:f + c]


def check_options(romdir):
    s = sim.Sim(romdir)
    kd = s.sym['_key_down']
    while s.pictures < 40: s.run(1)
    cop_title = s.ptr(0x80)
    # open options via F1, toggle option, exit with 1-frame Fire tap
    s.mem.w8(kd + 0x50, 0x80); s.run(4); s.mem.w8(kd + 0x50, 0); s.run(10)
    cop_opt = s.ptr(0x80)
    assert cop_opt != cop_title, 'F1 did not open options'
    s.joy = 0x200; s.run(2); s.joy = 0; s.run(2)
    s.fire = True; s.run(1); s.fire = False; s.run(20)
    assert s.ptr(0x80) != cop_opt, 'Fire tap did not exit options'
    assert not (s.z80(0xc029)[0] & 1), 'exiting options with Fire started a game'
    # re-open and exit with 1-frame F1 tap
    s.mem.w8(kd + 0x50, 0x80); s.run(4); s.mem.w8(kd + 0x50, 0); s.run(10)
    assert s.ptr(0x80) == cop_opt, 'F1 did not re-open options'
    s.mem.w8(kd + 0x50, 0x80); s.run(1); s.mem.w8(kd + 0x50, 0); s.run(20)
    assert s.ptr(0x80) != cop_opt, 'F1 tap immediately re-opened options'
    print('options: Fire and F1 exit clean')


def check_story_and_timing(romdir):
    # 1. Natural title -> story -> PLAYER 1 -> stage 1 flow, timing budget, and single fanfare
    s = sim.Sim(romdir)
    while s.pictures < 40: s.run(1)
    v_set, tr_base = s.sym['_set'], s.sym['_tracks']
    s.fire = True; s.run(4); s.fire = False
    f_story = f_p1 = f_play = None
    saw_story_px = saw_bogus_27 = in_ff = False
    fanfare_count = 0
    sets_after_story = []
    for f in range(1, 750):
        s.run(1)
        st = s.mem.r16(v_set); st = st - 65536 if st > 32767 else st
        at6 = s.mem.r16(tr_base + 6 * 24 + 12)
        now_ff = 0x107c <= at6 <= 0x10a7
        if now_ff and not in_ff: fanfare_count += 1
        in_ff = now_ff
        tr = text_str(s)
        if f_story is None and '4.5 BILLION' in tr:
            f_story = f
            saw_story_px = int((s.picture()[24:24 + 208] > 0).any(2).sum()) > 10000
        if f_p1 is None and 'PLAYER 1' in tr: f_p1 = f
        if f_p1 is not None and f_play is None:
            if not sets_after_story or sets_after_story[-1] != st: sets_after_story.append(st)
            if st == 27: saw_bogus_27 = True
        if f_play is None and (s.z80(0xc029)[0] & 1) and 'PLAYER 1' not in tr and 'FIGHT' not in tr and sum(1 for b in s.z80(0xd800, 512) if b) > 100:
            f_play = f
            break
    assert f_story is not None and saw_story_px, 'story intro screen did not render'
    assert f_story <= 65, f'story intro lagged ({f_story} frames, budget 65)'
    assert f_p1 is not None and f_p1 <= 530, f'PLAYER 1 lagged ({f_p1} frames, budget 530)'
    assert f_play is not None and f_play <= 700, f'stage 1 start lagged ({f_play} frames, budget 700)'
    assert not saw_bogus_27, f'detoured through set 27 at PLAYER 1: {sets_after_story}'
    assert fanfare_count == 1, f'expected 1 fanfare on natural story end, got {fanfare_count}'

    # 2. Skipping story on second Fire press still plays fanfare once and enters stage 1 promptly
    s = sim.Sim(romdir)
    while s.pictures < 40: s.run(1)
    tr_base = s.sym['_tracks']
    s.fire = True; s.run(4); s.fire = False
    in_ff, fanfare_skip, skipped_at = False, 0, None
    for f in range(1, 260):
        if f == 150: s.fire = True
        if f == 154: s.fire = False
        s.run(1)
        at6 = s.mem.r16(tr_base + 6 * 24 + 12)
        now_ff = 0x107c <= at6 <= 0x10a7
        if now_ff and not in_ff: fanfare_skip += 1
        in_ff = now_ff
        if f > 150 and skipped_at is None and (s.z80(0xc029)[0] & 1): skipped_at = f - 150
    assert skipped_at is not None and skipped_at <= 30, f'story skip failed or lagged ({skipped_at})'
    assert fanfare_skip == 1, f'expected 1 fanfare on story skip, got {fanfare_skip}'
    print('story: text at %df, PLAYER 1 at %df, play at %df, skip in %df, fanfare x1' % (f_story, f_p1, f_play, skipped_at))


def check_sample_and_ram(romdir):
    chunks = sound_chunks()
    chunk_map = dict(chunks)
    want_pieces = sample_pieces(2)
    want_pcm = b''.join(chunk_map[a][:n] for a, n in want_pieces)

    # Trigger death cry (cmd 0x08) from idle (where voice plays 1-word silence) and check bit-for-bit Paula playback
    s = PaulaSim(romdir)
    while s.pictures < 5: s.run_exact(1)
    q, qi = s.sym['_queue'], s.sym['_queue_in']
    idx = s.mem.r8(qi); s.mem.w8(q + idx, 0x08); s.mem.w8(qi, (idx + 1) & 31)
    s.record = True
    s.run_exact(105)

    # Check zero corruption of all sound_chip.bin chunks after game_boot + runtime
    corrupt = sum(sum(x != y for x, y in zip(orig, s.mem.r_block(a, len(orig)))) for a, orig in chunks)
    assert corrupt == 0, f'{corrupt} bytes of sound_chip.bin were corrupted in chip RAM'

    played_pieces = [(at, nb) for _, _, _, at, nb in s.reloads if nb > 2]
    assert played_pieces == want_pieces, f'Paula played {len(played_pieces)} pieces, expected {len(want_pieces)}'
    got_pcm = bytes(s.pcm[:len(want_pcm)])
    assert got_pcm == want_pcm, 'Paula death-cry PCM did not match sound_chip.bin bit-for-bit'
    print('sound RAM & Paula: 0 corrupted bytes, %d/%d death-cry pieces bit-exact (%d bytes)' % (
        len(played_pieces), len(want_pieces), len(got_pcm)))


def main():
    romdir = sys.argv[1]
    check_options(romdir)
    check_story_and_timing(romdir)
    check_sample_and_ram(romdir)


if __name__ == '__main__': main()
