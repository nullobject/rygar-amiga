#!/usr/bin/env python3
"""Times crowded fights on the emulated A500: builds the program with -DBENCH, which plays the same game whatever
its speed (see main.c), runs it in fs-uae without a window and reads the times it sends to the serial port.
The rounds run at the same time, each in its own copy of this folder.

usage: bench.py out.txt [--seconds N] [--compare old.txt] [round ...]

Rounds count from 0. out.txt gets a line for each picture: round, picture, raster lines for the game, raster lines for the
drawing, sprites, sum of the arcade's work memory. With --compare only pictures with the same sums count.
25 pictures a second is 626 lines a picture. The emulator runs as fast as it can, which does not change the times. Needs socat.
"""
import collections, os, shutil, subprocess, sys, tempfile, threading
HERE = os.path.dirname(os.path.abspath(__file__))
AMIGA, TOP = os.path.dirname(HERE), os.path.dirname(os.path.dirname(HERE))
sys.path[:0] = [TOP + '/tools']
import rygar_emu, fuzz68k
KICK13 = os.environ.get('KICK13', os.path.expanduser('~/Documents/FS-UAE/Kickstarts/kickstart-1.3.rom'))
CROWD = 20                                      # sprites


def play(r, at, tmp, seconds):
    d = '%s/%d' % (tmp, r)
    os.makedirs(d)
    for x in ('roms', 'tools', 'out', 'build'): os.symlink(TOP + '/' + x, d + '/' + x)
    a = d + '/amiga'
    shutil.copytree(AMIGA, a, symlinks=True)    # keeps the times, so that only main.c and start.s are compiled again
    defs = '-DBENCH' + ('' if not r else ' -DTEST_ROUND=%d -DTEST_FG=%d -DTEST_BG=%d' % (r, *at))
    subprocess.run(['make', 'adf', 'DEFS=' + defs], cwd=a, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    cat = subprocess.Popen(['socat', '-u', 'pty,raw,echo=0,link=%s/ser,wait-slave' % d, 'OPEN:%s/ser.txt,creat,trunc' % d])
    try:
        while not os.path.exists(d + '/ser'): threading.Event().wait(.05)
        subprocess.run(['timeout', str(seconds), 'fs-uae', '--amiga_model=A500', '--kickstart_file=' + KICK13, '--chip_memory=1024',
                        '--slow_memory=0', '--floppy_drive_0=build/rygar.adf', '--floppy_drive_speed=0', '--serial_port=%s/ser' % d,
                        '--base_dir=' + d, '--warp_mode=1', '--stdout'], cwd=a, env=dict(os.environ, SDL_VIDEODRIVER='offscreen', SDL_AUDIODRIVER='dummy'),
                       stdout=open(d + '/log.txt', 'w'), stderr=subprocess.STDOUT)
    finally: cat.terminate(); cat.wait()
    out = []
    for l in open(d + '/ser.txt', errors='replace').read().split('\n')[:-1]:
        if len(l) != 16: raise SystemExit('round %d: bad line %r' % (r, l))
        out.append(tuple(int(l[i:i + 4], 16) for i in (0, 4, 8, 12)))
    return out


def load(name):
    out = collections.defaultdict(list)
    for l in open(name):
        v = [int(x) for x in l.split()]
        out[v[0]].append(tuple(v[2:]))
    return out


def show(name, rows):
    n = max(1, len(rows))
    t = sorted(g + d for g, d, *_ in rows)
    if t: print('%-26s %5d pictures: game %4d, drawing %4d, both %4d lines, slowest tenth %4d; %3d%% in time' % (
        name, n, sum(x[0] for x in rows) // n, sum(x[1] for x in rows) // n, sum(t) // n, sum(t[-(n // 10 or 1):]) // (n // 10 or 1),
        100 * sum(x <= 626 for x in t) // n))


def main():
    a = sys.argv[1:]
    def opt(k, v):
        if k not in a: return v
        i = a.index(k); v = a[i + 1]; del a[i:i + 2]; return v
    seconds, old = int(opt('--seconds', 45)), opt('--compare', None)
    rounds = [int(x) for x in a[1:]] or [0, 4, 8, 13, 17, 22]
    at = fuzz68k.streams(rygar_emu.load_roms(TOP + '/roms')['banked'])
    got, errors = {}, []
    with tempfile.TemporaryDirectory() as tmp:
        def one(r):
            try: got[r] = play(r, at[r], tmp, seconds)
            except BaseException as e: errors.append('round %d: %s' % (r, e))
        ts = [threading.Thread(target=one, args=(r,)) for r in rounds]
        for t in ts: t.start()
        for t in ts: t.join()
    if errors: sys.exit('\n'.join(errors))
    with open(a[0], 'w') as f:
        for r in rounds:
            for i, v in enumerate(got[r]): f.write('%d %d %d %d %d %d\n' % (r, i, *v))
    busy = lambda rows: [x for x in rows if x[2] >= CROWD]
    if not old:
        for r in rounds: show('round %d, 20 or more' % r, busy(got[r]))
        show('all, 20 or more', [x for r in rounds for x in busy(got[r])])
        show('all pictures', [x for r in rounds for x in got[r]])
        return
    was, A, B = load(old), [], []
    for r in rounds:
        n = 0
        for x, y in zip(was[r], got[r]):
            if x[2:] != y[2:]: break
            n += 1
        print('round %d: the same play for %d of %d pictures' % (r, n, min(len(was[r]), len(got[r]))))
        A += was[r][:n]; B += got[r][:n]
    for name, f in (('20 or more', busy), ('all pictures', list)): show(name + ', before', f(A)); show(name + ', now', f(B))


if __name__ == '__main__': main()
