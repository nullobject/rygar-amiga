#!/usr/bin/env python3
"""The boot floppy: boot block, then everything loaded from address 1000 up. And the same as a
program to start from a hard drive.

usage: mkadf.py romdir program.bin boot.s out.adf out.exe
"""
import os, subprocess, sys
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), p) for p in ('../../tools',)]
import rygar_emu

R = rygar_emu.load_roms(sys.argv[1])
with open(sys.argv[2], 'rb') as f: prog = f.read()
room = 0x20000 - 0x1000 - len(prog)
with open(os.path.splitext(sys.argv[2])[0] + '.sym') as f:
    sym = {n: int(a, 16) for a, n in (l.split(':') for l in f.read().split())}
if room < 0: sys.exit('program too large by %d bytes' % -room)
if sym['_end'] > 0xfd000: sys.exit('variables too large by %d bytes' % (sym['_end'] - 0xfd000))
print('%d bytes left for the program, %d for variables' % (room, 0xfd000 - sym['_end']))
mem = bytearray(0xa0000)
def put(a, b): mem[a:a + len(b)] = b
put(0x1000, prog)
put(0x20000, R['banked'])
put(0x28000, R['fixed'][0x8000:])
put(0x30000, R['fixed'][:0x8000])
with open(os.path.dirname(os.path.abspath(sys.argv[2])) + '/sound_chip.bin', 'rb') as f: s, p = f.read(), 0
while p < len(s):                               # waves and samples over the Z80 code, see sounds.py
    a, n = int.from_bytes(s[p:p + 4], 'big'), int.from_bytes(s[p + 4:p + 8], 'big')
    put(a, s[p + 8:p + 8 + n]); p += 8 + n
put(0x38000, R['char'])
put(0x40000, R['fg'])
put(0x60000, R['bg'])
put(0x80000, R['spr'])
body = bytes(mem[0x1000:])
d = os.path.dirname(os.path.abspath(sys.argv[4]))
VASM = os.environ.get('VASM', 'vasmm68k_mot')
subprocess.check_call([VASM, '-quiet', '-m68000', '-Fbin', '-DPROGSIZE=%d' % len(body), '-o', d + '/boot.bin', sys.argv[3]])
with open(d + '/boot.bin', 'rb') as f: b = bytearray(f.read().ljust(1024, b'\0'))
s = 0
for i in range(0, 1024, 4):
    s += int.from_bytes(b[i:i + 4], 'big')
    s = (s & 0xffffffff) + (s >> 32)
b[4:8] = (~s & 0xffffffff).to_bytes(4, 'big')
disk = bytes(b) + body
print('%d KB of 880 used' % (len(disk) // 1024))
with open(sys.argv[4], 'wb') as f: f.write(disk.ljust(901120, b'\0'))
with open(d + '/rygar.img', 'wb') as f: f.write(body)
subprocess.check_call([VASM, '-quiet', '-m68000', '-Fhunkexe', '-kick1hunks', '-nosym', '-DHD', '-DPROGSIZE=%d' % len(body), '-I' + d, '-o', sys.argv[5], sys.argv[3]])
