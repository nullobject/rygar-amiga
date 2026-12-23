#!/bin/sh
# Builds build/rygar.adf with the GNU tools (gcc-m68k-linux-gnu, binutils). From amiga/.
set -e
P=m68k-linux-gnu-
[ build/sound_data.c -nt tools/sounds.py ] || python3 tools/sounds.py ../roms build > /dev/null
python3 -I ../tools/transz80.py ../roms ../build/game68k.s > /dev/null
python3 -I -c "
b = open('build/palettes.bin', 'rb').read()
print('const unsigned short palettes[] = {' + ','.join(str(b[i] << 8 | b[i + 1]) for i in range(0, len(b), 2)) + '};')" > build/palettes.c
CF="-m68000 -O2 -fno-strict-aliasing -fomit-frame-pointer -ffreestanding -fno-builtin -fleading-underscore -fno-pic -fno-tree-loop-distribute-patterns -Wall -Isrc $DEFS"
${P}gcc $CF $MF -c -o build/main.o src/main.c
${P}gcc $CF -c -o build/palettes.o build/palettes.c
${P}gcc $CF -c -o build/audio.o src/audio.c
${P}gcc $CF -c -o build/sound_data.o build/sound_data.c
python3 -I tools/gas.py build/start_gas.s src/start.s src/rt.s ../build/game68k.s
${P}as -m68000 --mri -o build/start.o build/start_gas.s
${P}ld -o build/rygar.elf build/start.o build/main.o build/palettes.o build/audio.o build/sound_data.o -T src/link.ld
${P}objcopy -O binary build/rygar.elf build/rygar.bin
${P}size build/rygar.elf
python3 -I tools/mkadf.py ../roms build/rygar.bin src/boot.s build/rygar.adf
