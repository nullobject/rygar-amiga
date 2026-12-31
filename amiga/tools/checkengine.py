#!/usr/bin/env python3
"""End-to-end checks on the simulated Amiga (sim.py): chip RAM sound integrity, cycle-accurate Paula sample
playback, options screen round-trip, and title -> story -> stage 1 transitions and fanfare.

usage: checkengine.py romdir
"""
import os, re, struct, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, '../../tools')]
import fuzz68k, rygar_emu, sim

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
    set_bob, fg_last, set_rows, rows, hud_pens = arr('set_bob'), arr('fg_last'), arr('set_rows'), arr('bg_rows'), arr('hud_pens')
    w = [b[i] << 8 | b[i + 1] for i in range(0, len(b), 2)]
    SETS, SET = 30, 7 + 16 * 7 + 16 * 8
    assert hud_pens == w[SETS * SET:][:16], 'hud_pens mismatch'
    skies = w[SETS * SET + 16:-1]             # the sets with a graded sky: their background rows are exact
    assert w[-1] == 0xffff and int(re.search(r'sky_sets = (\d+);', t)[1]) == sum(1 << n for n in skies), 'sky_sets mismatch'
    walls = {1, 4, 8, 10, 22, 27, 29}
    for n in range(SETS):
        orig = w[n * SET:(n + 1) * SET]
        assert set_bob[n * 7:(n + 1) * 7] == orig[:7], f'set {n} bob pens mismatch'
        if n not in walls:
            assert orig[6] == orig[0], f'set {n} scenery-only slot must duplicate pen 0'
        own = sum(1 for x in set_rows[:n * 16] if x & 0x80) * 7
        for k in range(16):                 # the foreground: the usual pens but for the last, as change_set() has it
            assert orig[7 + k * 7:7 + (k + 1) * 7] == orig[:6] + [fg_last[n * 16 + k]], f'set {n} foreground row {k} mismatch'
        for k in range(16):
            idx = set_rows[n * 16 + k] & 0x7f
            unpacked = rows[own + idx * 7:own + idx * 7 + 7]
            want = orig[7 + 16 * 7 + k * 8 + 1:7 + 16 * 7 + (k + 1) * 8]
            err = sum(abs((x >> sh & 15) - (y >> sh & 15)) for x, y in zip(unpacked, want) for sh in (0, 4, 8))
            assert err <= (0 if n in skies else 1), f'set {n} background row {k} packpal round-trip drift {err}'
    print('palettes: 30 sets pack/unpack round-trip and pen-0 invariants valid')


def z80_write(s, a, v):
    s.mem.w8(0x30000 + ((a ^ 0x8000) - 0x8000), v)


def enter_stage1(s):
    while s.pictures < 40: s.run(1)
    s.fire = True; s.run(4); s.fire = False
    for f in range(250):
        if f == 100: s.fire = True
        if f == 104: s.fire = False
        s.run(1)
        if (s.z80(0xc029)[0] & 1) and sum(1 for b in s.z80(0xd800, 512) if b) > 100:
            return
    raise AssertionError('failed to enter stage 1')


def check_hud_negative_y(romdir):
    """Verify off-top sprites (s[3] & 0x20, y = -24) do not bleed onto the bottom HUD strip."""
    s = sim.Sim(romdir)
    while s.pictures < 40: s.run(1)
    hud_before = s.picture()[214:230].copy()
    # Pick a sprite tile with non-zero pixels so a real HUD overlap would visibly change pixels.
    spr_rom = rygar_emu.load_roms(romdir)['spr']
    tile_idx = next(i for i in range(0, 256, 16) if any(spr_rom[i * 32:(i + 16) * 32]))
    slot0 = 0x30000 - 0x2000  # Z80 0xE000 (slot 0, preserved on title screen and tracked by hud_list[0])
    # 1. Negative Y: s[4] = 232 with bit 5 of s[3] set -> y = 232 - 256 = -24 (off top, must NOT touch bottom HUD).
    s.mem.w_block(slot0, bytes([0x04 | ((tile_idx >> 4) & 0xf0), tile_idx & 0xff, 0x02, 0x21, 232, 100, 0, 0]))
    s.run(6)
    hud_neg = s.picture()[214:230]
    if '_hud_cover' in s.sym:
        assert sum(s.mem.r_block(s.sym['_hud_cover'], 5 * 32)) == 0, 'negative-Y sprite marked hud_cover'
    assert (hud_neg == hud_before).all(), 'negative-Y sprite bled onto bottom HUD strip'
    # 2. Control: same sprite with positive Y (s[3] bit 5 clear -> y = +232) MUST mark hud_cover and draw onto bottom HUD.
    s.mem.w_block(slot0, bytes([0x04 | ((tile_idx >> 4) & 0xf0), tile_idx & 0xff, 0x02, 0x01, 232, 100, 0, 0]))
    s.run(6)
    hud_pos = s.picture()[214:230]
    if '_hud_cover' in s.sym:
        assert sum(s.mem.r_block(s.sym['_hud_cover'], 5 * 32)) > 0, 'positive-Y HUD sprite did not mark hud_cover'
    assert not (hud_pos == hud_before).all(), 'positive-Y control sprite did not render on bottom HUD'
    print('HUD clipping: negative-Y sprite ignored, positive-Y control rendered')


def check_pool_flushes(romdir):
    """Force TILE_POOL and bob_pool overflows during gameplay and verify hash tables stay orphan-free."""
    s = sim.Sim(romdir)
    need = ('_pool', '_pool_start', '_bob_pool', '_bob_start', '_fg', '_bg', '_bob_key', '_hard_key')
    if not all(k in s.sym for k in need):
        print('pool flushes: skipped (static symbols absent)')
        return
    enter_stage1(s)
    z80_write(s, 0xc0ee, 4)  # invincible while scrolling
    s.joy = 2
    s.run(20)
    # Push both pools right to their limits; turn left + jump + walk right + fire so new tiles, hard_strips, and bobs trigger flushes.
    p_start = s.mem.r32(s.sym['_pool_start'])
    b_start = s.mem.r32(s.sym['_bob_start'])
    s.mem.w32(s.sym['_pool'], p_start + 0xc000 - 48)
    s.mem.w32(s.sym['_bob_pool'], 0xec800 - 32)
    s.joy = 1; s.button2 = True; s.run(6)
    s.button2 = False; s.fire = True; s.run(6)
    s.fire = False; s.joy = 2; s.run(60)
    p_now = s.mem.r32(s.sym['_pool'])
    b_now = s.mem.r32(s.sym['_bob_pool'])
    assert p_start < p_now < p_start + 0xc000 - 48, f'TILE_POOL did not flush and repopulate ({p_now:#x})'
    assert b_start < b_now < 0xec800 - 32, f'bob_pool did not flush and repopulate ({b_now:#x})'

    # Verify every populated hash-table entry is reachable via linear probing from its true initial hash.
    for name in ('_fg', '_bg'):
        keys = [s.mem.r16(s.sym[name] + 1060 + 2 * i) for i in range(1024)]
        for i, key in enumerate(keys):
            if key == 0xffff: continue
            h = ((key & 1023) ^ ((key >> 10) << 6)) & 1023
            while keys[h] != key:
                assert keys[h] != 0xffff, f'{name}.key[{i}]={key:#x} orphaned after flush_tiles'
                h = (h + 1) & 1023
    bkeys = [s.mem.r32(s.sym['_bob_key'] + 4 * i) for i in range(512)]
    for i, key in enumerate(bkeys):
        if not key: continue
        code, flip, colour = key & 0x1fff, (key >> 13) & 7, (key >> 16) & 15
        h = (code ^ (code >> 6) ^ (colour << 4) ^ (flip << 7)) & 511
        while bkeys[h] != key:
            assert bkeys[h] != 0, f'bob_key[{i}]={key:#x} orphaned after flush_bobs'
            h = (h + 1) & 511
    hkeys = [s.mem.r32(s.sym['_hard_key'] + 4 * i) for i in range(64)]
    for i, key in enumerate(hkeys):
        if not key: continue
        code, flip, strip = key & 0x1fff, (key >> 13) & 3, (key >> 15) & 31
        h = (code ^ (code >> 6) ^ (flip << 4) ^ (strip << 5)) & 63
        while hkeys[h] != key:
            assert hkeys[h] != 0, f'hard_key[{i}]={key:#x} orphaned after flush_bobs'
            h = (h + 1) & 63
    print('pool flushes: TILE_POOL & bob_pool flushed and repopulated with 0 orphaned hash entries')


def check_continue_and_sun(romdir):
    """Verify CONTINUE prompt recovery after losing last life, and sun-round (round 3) rendering."""
    # 1. Continue flow in Stage 1
    s = sim.Sim(romdir)
    enter_stage1(s)
    z80_write(s, 0xc0a0, 1)  # last life
    s.joy = 2
    cont_at = None
    for k in range(700):
        s.run(1)
        if bytes(s.z80(0xd14c, 4)) == b'CONT':
            cont_at = k; break
    assert cont_at is not None, 'did not reach CONTINUE screen on last life'
    s.joy = 0; s.fire = True; s.run(6); s.fire = False; s.run(60)
    assert bytes(s.z80(0xd14c, 4)) != b'CONT', 'Fire did not accept CONTINUE'
    assert (s.z80(0xc029)[0] & 1) and s.z80(0xc0a0)[0] >= 2, 'game did not resume with restored lives after CONTINUE'

    # 2. Sun round (round 3, SUN set) + stage transition + ring scrolling
    s2 = sim.Sim(romdir)
    enter_stage1(s2)
    fg3, bg3 = fuzz68k.streams(rygar_emu.load_roms(romdir)['banked'])[3]
    for a, v in ((0xc104, 2), (0xc107, fg3 & 255), (0xc108, fg3 >> 8),
                 (0xc137, bg3 & 255), (0xc138, bg3 >> 8), (0xc09e, s2.z80(0xc09e)[0] | 0x40), (0xc0ee, 4)):
        z80_write(s2, a, v)
    sun_at = None
    for k in range(900):
        s2.joy = 2
        s2.run(1)
        if '_sun_on' in s2.sym and s2.mem.r8(s2.sym['_sun_on']):
            sun_at = k; break
        if '_sun_on' not in s2.sym and s2.z80(0xc104)[0] == 3 and k > 750:
            sun_at = k; break
    assert sun_at is not None, 'sun round (round 3) did not activate sun rendering'
    s2.run(60)  # scroll with sun active across columns/ring
    px = int((s2.picture()[28:28 + 184] > 0).any(2).sum())
    assert px > 15000, f'sun round playfield rendered mostly blank ({px} non-black pixels)'
    print('continue & sun round: CONTINUE resumed at %df (lives=%d), round 3 sun active at %df (%d px)' % (
        cont_at, s.z80(0xc0a0)[0], sun_at, px))


def check_bg_fill_blank(romdir):
    """Verify fill_blank(&bg) aligns bitplanes to c0*2 when Stage 1 starts after the attract demo."""
    s = sim.Sim(romdir)
    # Wait for the attract-mode sunset demo (set 28) to run, then start a game and skip the story.
    while s.mem.r16(s.sym['_set']) != 28 and s.pictures < 2000:
        s.run(2)
    assert s.mem.r16(s.sym['_set']) == 28, 'never entered attract-mode demo (set 28)'
    s.run(120)
    s.fire = True; s.run(8); s.fire = False
    for f in range(900):
        if f == 120: s.fire = True
        if f == 128: s.fire = False
        s.run(1)
        if s.mem.r16(s.sym['_set']) == 0 and f > 130:
            s.run(320)
            break
    assert s.mem.r16(s.sym['_set']) == 0, 'did not reach Stage 1 after attract-mode demo'
    img = s.picture()
    # Stage 1's sky is graded: on a line it has its row's pens 6 and 7 and nothing else
    with open(BUILD + '/palettes.bin', 'rb') as f: p = f.read()
    pens = lambda row: {tuple((p[o] << 8 | p[o + 1]) >> sh & 15 for sh in (8, 4, 0)) for o in ((7 + 16 * 7 + row * 8 + i) * 2 for i in (6, 7))}
    # Check left (c < 40, previously pen 4 #220), middle, and right (c >= 40, previously pen 2 #220/#ed9)
    for x, y in ((40, 36), (120, 36), (220, 36), (80, 92), (168, 92), (232, 92)):
        got, sky = tuple(int(v) // 17 for v in img[y, x]), pens((y - 28 + 40) >> 4)
        assert got in sky, f'Stage 1 sky corrupted at ({x},{y}): got {got}, expected one of {sky}'
    print('bg fill_blank: Stage 1 sky after attract demo clean (the two pens of its row across c<40 and c>=40)')


def check_player_colours(romdir):
    """Verify the HUD's PLAYER 1 shows during play, and that player 2 plays in the colours of their own round."""
    s = sim.Sim(romdir)
    while s.pictures < 40: s.run(1)
    playing = lambda: (s.z80(0xc029)[0] & 1) and sum(1 for b in s.z80(0xd800, 512) if b) > 100
    turn = lambda: int.from_bytes(s.z80(0xc030, 2), 'little')      # the block of the player whose turn it is
    for f in range(400):                    # a game for two, and the second push skips the story
        if f in (0, 100): s.send_key(0x02, True)
        if f in (4, 104): s.send_key(0x02, False)
        s.run(1)
        if f > 104 and playing(): break
    assert playing() and turn() == 0xc09e, 'no game for two players'
    s.run(150)
    name = s.picture()[10:18, 16:72].astype(int)
    red = int(((name[..., 0] > 150) & (name[..., 1] < 80) & (name[..., 2] < 80)).sum())
    assert red > 50, f'PLAYER 1 in the HUD does not show ({red} red pixels)'
    s.joy = 2                               # player 1 walks on until something gets them
    for f in range(2000):
        s.run(1)
        if turn() == 0xc18e: break
    assert turn() == 0xc18e, "player 2's turn did not come"
    s.joy = 0
    z80_write(s, 0xc104, 4)                 # as if player 1 had got to round 5
    s.run(300)
    assert turn() == 0xc18e and s.z80(0xc1f4)[0] == 0, "player 2's turn was over too soon"
    if '_set' in s.sym:
        got = s.mem.r16(s.sym['_set'])
        assert got == 0, f'player 2 is in round 1 but drawn in the colours of set {got}'
    print('players: PLAYER 1 shows in the HUD (%d red pixels), player 2 has the colours of their own round' % red)


def main():
    romdir = sys.argv[1]
    check_options(romdir)
    check_story_and_timing(romdir)
    check_sample_and_ram(romdir)
    check_palettes_roundtrip()
    check_hud_negative_y(romdir)
    check_pool_flushes(romdir)
    check_continue_and_sun(romdir)
    check_bg_fill_blank(romdir)
    check_player_colours(romdir)


if __name__ == '__main__': main()
