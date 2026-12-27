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
        self.paula = [{'lc': 0, 'len': 1, 'per': 400, 'vol': 0, 'at': 0, 'left': 0, 'clk': 0.0, 'on': False} for _ in range(4)]
        self.record, self.pcm, self.reloads = False, [], []

    def write(self, r, v):
        super().write(r, v)
        if r == 0x96:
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
    with open(BUILD + '/sound_chip.bin', 'rb') as f: d = f.read()
    p, out = 0, []
    while p < len(d):
        a, n = struct.unpack('>II', d[p:p + 8])
        out.append((a, d[p + 8:p + 8 + n])); p += 8 + n
    return out


def sample_pieces(index):
    with open(BUILD + '/sound_data.c') as f: t = f.read()
    ps = [(int(a, 0), int(w) * 2) for a, w in re.findall(r'\{(0x[0-9a-fA-F]+), (\d+)\}', re.search(r'pieces\[\] = \{(.*?)\};', t, re.S)[1])]
    ss = [(int(a), int(b)) for a, b in re.findall(r'\{(\d+), (\d+)\}', re.search(r'samples\[\] = \{(.*?)\};', t, re.S)[1])]
    f, c = ss[index]
    return ps[f:f + c]


def tap_key(s, code, hold=4, wait=10):
    s.send_key(code, True); s.run(hold); s.send_key(code, False); s.run(wait)


def check_options(romdir):
    s = sim.Sim(romdir)
    while s.pictures < 40: s.run(1)
    cop_title = s.ptr(0x80)
    # open options via real CIA-A F1 keystroke (exercises level3 scancode decode & handshake), toggle up_jumps, exit with Fire
    tap_key(s, 0x50, 4, 10)
    cop_opt = s.ptr(0x80)
    assert cop_opt != cop_title, 'F1 via CIA-A did not open options'
    assert s.key_handshakes >= 2, f'CIA-A keyboard handshake did not complete ({s.key_handshakes})'
    assert (s.dmacon & 0x20) == 0, 'options screen did not disable sprite DMA'
    s.joy = 0x200; s.run(2); s.joy = 0; s.run(2)
    s.fire = True; s.run(1); s.fire = False; s.run(20)
    assert s.ptr(0x80) != cop_opt, 'Fire tap did not exit options'
    assert not (s.z80(0xc029)[0] & 1), 'exiting options with Fire started a game'
    # verify up_jumps actually maps joystick Up to arcade jump (INPUTS[1] bit 1)
    s.joy = 0x100; s.run(6)
    inp1 = s.z80(0xf801)[0]
    s.joy = 0; s.run(4)
    assert inp1 & 2, f'up_jumps enabled in options did not assert jump on joystick Up (INPUTS[1]={inp1:#x})'
    # re-open and toggle back off, then exit with 1-frame F1 tap via CIA-A
    tap_key(s, 0x50, 4, 20)
    assert s.ptr(0x80) == cop_opt, 'F1 did not re-open options'
    s.joy = 0x200; s.run(2); s.joy = 0; s.run(2)
    tap_key(s, 0x50, 1, 25)
    assert s.ptr(0x80) != cop_opt, 'F1 tap immediately re-opened options'
    # verify 2-player start via key '2' (raw code 0x02) enters story/game
    s.send_key(0x02, True)
    p0 = s.pictures
    while s.pictures < p0 + 2: s.run(1)
    s.send_key(0x02, False)
    started_2p = False
    for _ in range(200):
        s.run(1)
        if '4.5 BILLION' in text_str(s) or (s.z80(0xc029)[0] & 1):
            started_2p = True
            break
    assert started_2p, 'key 2 did not start 2-player game'
    print('options & CIA-A keyboard: F1/Fire exit, %d handshakes, up_jumps, and 2P start clean' % s.key_handshakes)


def check_story_and_timing(romdir):
    # 1. Natural title -> story -> PLAYER 1 -> stage 1 flow, timing budget, and single fanfare
    s = sim.Sim(romdir)
    while s.pictures < 40: s.run(1)
    v_set, tr_base = s.sym.get('_set'), s.sym.get('_tracks')
    s.fire = True; s.run(4); s.fire = False
    f_story = f_p1 = f_play = None
    saw_story_px = saw_bogus_27 = in_ff = False
    fanfare_count = 0
    sets_after_story = []
    for f in range(1, 750):
        s.run(1)
        st = None
        if v_set is not None:
            st = s.mem.r16(v_set); st = st - 65536 if st > 32767 else st
        if tr_base is not None:
            at6 = s.mem.r16(tr_base + 6 * 24 + 12)
            now_ff = 0x107c <= at6 <= 0x10a7
            if now_ff and not in_ff: fanfare_count += 1
            in_ff = now_ff
        tr = text_str(s)
        if f_story is None and '4.5 BILLION' in tr:
            f_story = f
            saw_story_px = int((s.picture()[24:24 + 208] > 0).any(2).sum()) > 10000
        if f_p1 is None and 'PLAYER 1' in tr: f_p1 = f
        if f_p1 is not None and f_play is None and st is not None:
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
    if tr_base is not None:
        assert fanfare_count == 1, f'expected 1 fanfare on natural story end, got {fanfare_count}'

    # 2. Skipping story on second Fire press still plays fanfare once and enters stage 1 promptly
    s = sim.Sim(romdir)
    while s.pictures < 40: s.run(1)
    tr_base = s.sym.get('_tracks')
    s.fire = True; s.run(4); s.fire = False
    in_ff, fanfare_skip, skipped_at = False, 0, None
    for f in range(1, 260):
        if f == 150: s.fire = True
        if f == 154: s.fire = False
        s.run(1)
        if tr_base is not None:
            at6 = s.mem.r16(tr_base + 6 * 24 + 12)
            now_ff = 0x107c <= at6 <= 0x10a7
            if now_ff and not in_ff: fanfare_skip += 1
            in_ff = now_ff
        if f > 150 and skipped_at is None and (s.z80(0xc029)[0] & 1): skipped_at = f - 150
    assert skipped_at is not None and skipped_at <= 30, f'story skip failed or lagged ({skipped_at})'
    if tr_base is not None:
        assert fanfare_skip == 1, f'expected 1 fanfare on story skip, got {fanfare_skip}'
    print('story: text at %df, PLAYER 1 at %df, play at %df, skip in %df, fanfare x%s' % (
        f_story, f_p1, f_play, skipped_at, fanfare_count if tr_base is not None else '?'))


def check_sample_and_ram(romdir):
    chunks = sound_chunks()
    chunk_map = dict(chunks)
    # Validate all 3 ADPCM samples' piece geometry (even Chip RAM addresses, >= 340 B each, present in sound_chip.bin)
    for idx in range(3):
        ps = sample_pieces(idx)
        assert ps, f'sample {idx} has no pieces'
        for a, nb in ps:
            assert (a & 1) == 0 and a < 0x100000, f'sample {idx} piece bad addr {a:#x}'
            assert nb >= 340, f'sample {idx} piece too short ({nb} B < 340)'
            assert a in chunk_map and len(chunk_map[a]) >= nb, f'sample {idx} piece missing from sound_chip.bin'
    want_pieces = sample_pieces(2)
    want_pcm = b''.join(chunk_map[a][:n] for a, n in want_pieces)

    # Trigger death cry (cmd 0x08) from idle (where voice plays 1-word silence) and check bit-for-bit Paula playback
    s = PaulaSim(romdir)
    while s.pictures < 5: s.run_exact(1)
    q, qi = s.sym.get('_queue'), s.sym.get('_queue_in')
    if q is not None and qi is not None:
        idx = s.mem.r8(qi); s.mem.w8(q + idx, 0x08); s.mem.w8(qi, (idx + 1) & 31)
        s.record = True
        s.run_exact(105)

    # Check zero corruption of all sound_chip.bin chunks after game_boot + runtime
    corrupt = sum(sum(x != y for x, y in zip(orig, s.mem.r_block(a, len(orig)))) for a, orig in chunks)
    assert corrupt == 0, f'{corrupt} bytes of sound_chip.bin were corrupted in chip RAM'

    if q is not None and qi is not None:
        played_pieces = [(at, nb) for _, _, _, at, nb in s.reloads if nb > 2]
        assert played_pieces == want_pieces, f'Paula played {len(played_pieces)} pieces, expected {len(want_pieces)}'
        got_pcm = bytes(s.pcm[:len(want_pcm)])
        assert got_pcm == want_pcm, 'Paula death-cry PCM did not match sound_chip.bin bit-for-bit'
        print('sound RAM & Paula: 0 corrupted bytes, 3 samples valid, %d/%d death-cry pieces bit-exact (%d bytes)' % (
            len(played_pieces), len(want_pieces), len(got_pcm)))
    else:
        print('sound RAM & Paula: 0 corrupted bytes, 3 samples valid (static symbols absent)')


def check_palettes_roundtrip():
    """Verify packpal.py output unpacks identically to main.c:change_set() and keeps pen-0 duplication invariant."""
    with open(BUILD + '/palettes.bin', 'rb') as f: b = f.read()
    with open(BUILD + '/palettes.c') as f: t = f.read()
    arr = lambda name: [int(x) for x in re.search(r'\b%s\[\] = \{(.*?)\};' % name, t, re.S)[1].split(',')]
    set_bob, set_rows, rows, hud_pens = arr('set_bob'), arr('set_rows'), arr('rows'), arr('hud_pens')
    w = [b[i] << 8 | b[i + 1] for i in range(0, len(b), 2)]
    SETS, SET = 30, 7 + 16 * 7 + 16 * 8
    assert hud_pens == w[SETS * SET:], 'hud_pens mismatch'
    walls = {1, 4, 8, 10, 22, 27, 29}
    for n in range(SETS):
        orig = w[n * SET:(n + 1) * SET]
        assert set_bob[n * 7:(n + 1) * 7] == orig[:7], f'set {n} bob pens mismatch'
        if n not in walls:
            assert orig[6] == orig[0], f'set {n} scenery-only slot must duplicate pen 0'
        own = sum(1 for x in set_rows[:n * 32] if x & 0x80) * 7
        for k in range(32):
            idx = set_rows[n * 32 + k] & 0x7f
            unpacked = rows[own + idx * 7:own + idx * 7 + 7]
            want = orig[7 + k * 7:7 + (k + 1) * 7] if k < 16 else orig[7 + 16 * 7 + (k - 16) * 8 + 1:7 + 16 * 7 + (k - 15) * 8]
            err = sum(abs((x >> sh & 15) - (y >> sh & 15)) for x, y in zip(unpacked, want) for sh in (0, 4, 8))
            assert err <= 1, f'set {n} row {k} packpal round-trip drift {err} > 1'
    print('palettes: 30 sets pack/unpack round-trip and pen-0 invariants valid')


def main():
    romdir = sys.argv[1]
    check_options(romdir)
    check_story_and_timing(romdir)
    check_sample_and_ram(romdir)
    check_palettes_roundtrip()


if __name__ == '__main__': main()
