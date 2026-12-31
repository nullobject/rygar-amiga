#!/usr/bin/env python3
"""Times crowded fights on the emulated A500: builds the program with -DBENCH, which plays the same game whatever
its speed (see main.c), runs it in fs-uae without a window and reads the times it sends to the serial port.
The rounds run at the same time, each in its own copy of this folder.

usage: bench.py out.txt [--seconds N] [--stop-at N] [--compare old.txt] [--pictures]
                [--min-pictures N] [--max-lines N] [--min-in-time P] [round ...]

Rounds count from 0. out.txt gets a line for each picture: round, picture, raster lines for the game, raster lines
for the drawing, sprites, a sum of the sprite list, lines for each part of the drawing, frames it stayed on the
screen, and 1 if it is of the game being played: not scenery being put up or coloured again, a fade or a screen
with much text (with --pictures a sum of the picture instead). The line "in play" counts only those. With --compare
the same is printed for old.txt, and only pictures with the same sprites in both count.

With --pictures the program makes a sum of all that each picture shows, and of the game's work memory, instead of
the times: that takes several frames a picture, so play for some 240 seconds to get to the crowds. With --compare
it then says how many pictures are the same as in old.txt, which was made the same way.

25 pictures a second is 626 lines a picture. The emulator runs as fast as it can, which does not change the times.
Needs socat.
"""
import collections, os, shutil, subprocess, sys, tempfile, threading, time
HERE = os.path.dirname(os.path.abspath(__file__))
AMIGA, TOP = os.path.dirname(HERE), os.path.dirname(os.path.dirname(HERE))
sys.path[:0] = [TOP + '/tools']
import rygar_emu, fuzz68k
KICK13 = os.environ.get('KICK13', os.path.expanduser('~/Documents/FS-UAE/Kickstarts/kickstart-1.3.rom'))
CROWD = 20                                      # sprites


def play(r, at, tmp, seconds, bench='-DBENCH', stop_at=0, min_pictures=1):
    d = '%s/%d' % (tmp, r)
    os.makedirs(d)
    for x in ('roms', 'tools', 'out', 'build'): os.symlink(TOP + '/' + x, d + '/' + x)
    a = d + '/amiga'
    shutil.copytree(AMIGA, a, symlinks=True)    # keeps the times, so that only main.c and start.s are compiled again
    defs = bench + ('' if not r else ' -DTEST_ROUND=%d -DTEST_FG=%d -DTEST_BG=%d' % (r, *at))
    mk = subprocess.run(['make', 'adf', 'DEFS=' + defs], cwd=a, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if mk.returncode: raise RuntimeError('make adf failed:\n' + '\n'.join(mk.stdout.splitlines()[-30:]))
    cat = subprocess.Popen(['socat', '-u', 'pty,raw,echo=0,link=%s/ser,wait-slave' % d, 'OPEN:%s/ser.txt,creat,trunc' % d])
    env = dict(os.environ,
               SDL_VIDEODRIVER=os.environ.get('SDL_VIDEODRIVER', 'offscreen'),
               SDL_AUDIODRIVER=os.environ.get('SDL_AUDIODRIVER', 'dummy'))
    try:
        while not os.path.exists(d + '/ser'): threading.Event().wait(.05)
        with open(d + '/log.txt', 'w') as logf:
            proc = subprocess.Popen(
                ['fs-uae', '--amiga_model=A500', '--kickstart_file=' + KICK13, '--chip_memory=1024',
                 '--slow_memory=0', '--floppy_drive_0=build/rygar.adf', '--floppy_drive_speed=0',
                 '--serial_port=%s/ser' % d, '--base_dir=' + d, '--warp_mode=1', '--stdout'],
                cwd=a, env=env, stdout=logf, stderr=subprocess.STDOUT)
            try:
                deadline = time.monotonic() + seconds
                while proc.poll() is None and time.monotonic() < deadline:
                    if stop_at and os.path.exists(d + '/ser.txt'):
                        with open(d + '/ser.txt', 'rb') as sf:
                            if sf.read().count(b'\n') >= stop_at + 1:
                                break
                    time.sleep(0.25)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try: proc.wait(timeout=5)
                    except subprocess.TimeoutExpired: proc.kill(); proc.wait()
    finally: cat.terminate(); cat.wait()
    out = []
    if os.path.exists(d + '/ser.txt'):
        with open(d + '/ser.txt', errors='replace') as f:
            lines = f.read().split('\n')[:-1]
        for l in lines:
            if len(l) != 44: raise SystemExit('round %d: bad line %r' % (r, l))
            out.append([int(l[i:i + 4], 16) for i in range(0, 44, 4)])
    if stop_at and len(out) > stop_at + 1: out = out[:stop_at + 1]
    # the frames a picture was worked on, from when the one before it went up to when it did
    for x, y in zip(out, out[1:]): x[9] = (y[9] - x[9]) & 0xffff
    for i in range(0, len(out), 64):    # the lines are sent after every 64th picture, which takes several frames
        for x in out[max(i - 2, 0):i + 2]: x[9] = 0
    rows = [tuple(x) for x in out[:-1]]
    if len(rows) < min_pictures:
        tail = ''
        if os.path.exists(d + '/log.txt'):
            with open(d + '/log.txt', errors='replace') as lf:
                tail = '\n--- tail fs-uae log.txt ---\n' + '\n'.join(lf.read().splitlines()[-40:])
        raise RuntimeError('only %d pictures captured (expected >= %d)%s' % (len(rows), min_pictures, tail))
    return rows


def load(name):
    out = collections.defaultdict(list)
    with open(name) as f:
        for l in f:
            v = [int(x) for x in l.split()]
            out[v[0]].append(tuple(v[2:]))
    return out


def frames(f):
    if not f: return 'no frames counted'
    return '%.1f pictures a second, frames a picture: ' % (50 * len(f) / sum(f)) + ', '.join(
        '%d: %d%%' % (k, round(100 * v / len(f))) for k, v in sorted(collections.Counter(min(x, 5) for x in f).items()))


def show(name, rows):
    n = max(1, len(rows))
    t = sorted(g + d for g, d, *_ in rows)
    if t: print('%-26s %5d pictures: game %4d, drawing %4d, both %4d lines, slowest tenth %4d; %3d%% in time' % (
        name, n, sum(x[0] for x in rows) // n, sum(x[1] for x in rows) // n, sum(t) // n, sum(t[-(n // 10 or 1):]) // (n // 10 or 1),
        100 * sum(x <= 626 for x in t) // n))
    if t and len(rows[0]) > 4: print(' ' * 27 + 'drawing: ' + ', '.join('%s %d' % (k, sum(x[4 + i] for x in rows) // n) for i, k in enumerate(
        ('restoring', 'layers', 'sprites', 'text', 'the rest'))) + '; ' + frames([x[9] for x in rows if x[9]]))


def show_play(name, rows):
    """the pictures that the program marks as play: no scenery put up or coloured again, no fade, not much text"""
    f = [x[9] for x in rows if len(x) > 10 and x[10] and x[9]]
    if f: print('%-26s %5d pictures: %s; %d frames lost' % (name, len(f), frames(f), sum(f) - 2 * len(f)))


def main():
    a = sys.argv[1:]
    def opt(k, v):
        if k not in a: return v
        i = a.index(k)
        if i + 1 >= len(a): sys.exit('missing value for %s' % k)
        v = a[i + 1]; del a[i:i + 2]; return v
    seconds, old = int(opt('--seconds', 45)), opt('--compare', None)
    stop_at = int(opt('--stop-at', 0))
    min_pictures = int(opt('--min-pictures', 1))
    max_lines = int(opt('--max-lines', 0))
    min_in_time = int(opt('--min-in-time', 0))
    pictures = '--pictures' in a
    if pictures: a.remove('--pictures')
    rounds = [int(x) for x in a[1:]] or [0, 4, 8, 13, 17, 22]
    at = fuzz68k.streams(rygar_emu.load_roms(TOP + '/roms')['banked'])
    got, errors = {}, []
    with tempfile.TemporaryDirectory() as tmp:
        def one(r):
            try: got[r] = play(r, at[r], tmp, seconds, '-DBENCH=2' if pictures else '-DBENCH', stop_at, min_pictures)
            except BaseException as e: errors.append('round %d: %s' % (r, e))
        ts = [threading.Thread(target=one, args=(r,)) for r in rounds]
        for t in ts: t.start()
        for t in ts: t.join()
    if errors: sys.exit('\n'.join(errors))
    with open(a[0], 'w') as f:
        for r in rounds:
            for i, v in enumerate(got[r]): f.write('%d %d %s\n' % (r, i, ' '.join(map(str, v))))
    busy = lambda rows: [x for x in rows if x[2] >= CROWD]
    if pictures:
        if not old: return
        was = load(old)
        for r in rounds:
            pairs = [(i, x, y) for i, (x, y) in enumerate(zip(was[r], got[r]))]
            bad = [i for i, x, y in pairs if x[2:4] != y[2:4] or x[10] != y[10]]
            print('round %d: %d of %d pictures the same%s' % (r, len(pairs) - len(bad), len(pairs), bad and ', not ' + ' '.join(map(str, bad[:12])) or ''))
        return
    if not old:
        for r in rounds: show('round %d, 20 or more' % r, busy(got[r]))
        all_rows = [x for r in rounds for x in got[r]]
        show('all, 20 or more', [x for r in rounds for x in busy(got[r])])
        show('all pictures', all_rows)
        show_play('in play', all_rows)
        if max_lines or min_in_time:
            t = [g + d for g, d, *_ in all_rows]
            avg = sum(t) // max(1, len(t))
            pct = 100 * sum(x <= 626 for x in t) // max(1, len(t))
            if max_lines and avg > max_lines:
                sys.exit('FAIL: average lines %d > %d' % (avg, max_lines))
            if min_in_time and pct < min_in_time:
                sys.exit('FAIL: in-time %d%% < %d%%' % (pct, min_in_time))
            print('GATE PASS: %d pictures across rounds %s (avg %d <= %d lines, %d%% >= %d%% in time)' % (
                len(all_rows), rounds, avg, max_lines or 9999, pct, min_in_time))
        return
    was, A, B = load(old), [], []
    for r in rounds:
        n = 0
        for x, y in zip(was[r], got[r]):
            if x[2:4] != y[2:4]: break
            n += 1
        print('round %d: the same play for %d of %d pictures' % (r, n, min(len(was[r]), len(got[r]))))
        A += was[r][:n]; B += got[r][:n]
    for name, f in (('20 or more', busy), ('all pictures', list)): show(name + ', before', f(A)); show(name + ', now', f(B))
    show_play('in play, before', A); show_play('in play, now', B)


if __name__ == '__main__': main()
