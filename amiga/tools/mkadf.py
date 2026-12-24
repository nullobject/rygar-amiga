#!/usr/bin/env python3
"""The boot floppy: boot block, then everything loaded from address 1000 up.

usage: mkadf.py romdir program.bin boot.s out.adf
"""
import os, subprocess, sys
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), p) for p in ('.', '../../tools')]
import gas, rygar_emu

CROSS = os.environ.get('CROSS', 'm68k-linux-gnu-')
R = rygar_emu.load_roms(sys.argv[1])
prog = open(sys.argv[2], 'rb').read()
assert len(prog) <= 0x20000 - 0x1000, 'program too large: %x' % len(prog)
mem = bytearray(0xa0000)
def put(a, b): mem[a:a + len(b)] = b
put(0x1000, prog)
put(0x20000, R['banked'])
put(0x28000, R['fixed'][0x8000:])
put(0x30000, R['fixed'][:0x8000])
s, p = open(os.path.dirname(os.path.abspath(sys.argv[2])) + '/sound_chip.bin', 'rb').read(), 0
while p < len(s):                               # waves and samples over the Z80 code, see sounds.py
    a, n = int.from_bytes(s[p:p + 4], 'big'), int.from_bytes(s[p + 4:p + 8], 'big')
    put(a, s[p + 8:p + 8 + n]); p += 8 + n
put(0x38000, R['char'])
put(0x40000, R['fg'])
put(0x60000, R['bg'])
put(0x80000, R['spr'])
body = bytes(mem[0x1000:])
d = os.path.dirname(os.path.abspath(sys.argv[4]))
open(d + '/boot_gas.s', 'w').write('PROGSIZE equ %d\n' % len(body) + gas.convert([open(sys.argv[3]).read()]))
for c in ([CROSS + 'as', '-m68000', '--mri', '-o', 'boot.o', 'boot_gas.s'],
          [CROSS + 'ld', '-Ttext=0', '-e', '0', '-o', 'boot.elf', 'boot.o'],
          [CROSS + 'objcopy', '-O', 'binary', '-j', '.text', 'boot.elf', 'boot.bin']): subprocess.check_call(c, cwd=d)
b = bytearray(open(d + '/boot.bin', 'rb').read().ljust(1024, b'\0'))
s = 0
for i in range(0, 1024, 4):
    s += int.from_bytes(b[i:i + 4], 'big')
    s = (s & 0xffffffff) + (s >> 32)
b[4:8] = (~s & 0xffffffff).to_bytes(4, 'big')
disk = bytes(b) + body
print('%d KB of 880 used' % (len(disk) // 1024))
open(sys.argv[4], 'wb').write(disk.ljust(901120, b'\0'))
