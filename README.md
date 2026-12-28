# Rygar for the Amiga (OCS)

A port of Tecmo's arcade game Rygar to a 1 MB Amiga 500, made by translating the
arcade program rather than rewriting it. The method is that of oscar-amiga.

Put the ROM files of the MAME set `rygar` in `roms/`. The ROMs and everything made
from them (listings, translated code, graphics, disks) stay out of the repository.

## What is here

| file | what it does |
| --- | --- |
| `tools/rygar_core.c`, `rygar_emu.py` | the arcade board as a library: runs, records, draws |
| `tools/disz80.py`, `program.py` | disassembler; which bytes are code, control flow and stack use |
| `tools/maps.py` | the level data of the 27 rounds |
| `tools/transz80.py` | translates the Z80 program to 68000 assembly |
| `amiga/src/rt.s` | runtime of the translated code (main program and interrupt as two threads) |
| `tools/verify68k.py`, `fuzz68k.py` | run the 68000 code next to the arcade and compare all of RAM every frame |
| `tools/sound_core.c`, `sound.py` | the arcade's sound board: its Z80 program with models of the YM3526 and MSM5205 |
| `tools/samples.py` | machine states from every round and screen, for the palettes |
| `amiga/src/main.c`, `start.s` | the engine: playfields, bobs, sprites, copper lists; entry and interrupts |
| `amiga/src/audio.c` | the sound program and the FM channels on Paula |
| `amiga/tools/palettes.py`, `sounds.py` | make the colours, and the waves, volume tables and samples |
| `amiga/tools/sim.py` | runs the Amiga program on a bare 68000: pictures next to the arcade's, profiles |
| `amiga/tools/bench.py` | times crowded fights on the emulated A500, in a game that plays the same every time; compares the speed of two versions, or with `--pictures` what they draw |
| `amiga/tools/checksound.py` | the Amiga's sound next to the arcade's: same notes at the same ticks, or WAV files |
| `amiga/tools/checkinput.py` | taps fire and jump on the simulated Amiga and counts the pushes that reach the game |
| `amiga/tools/checkengine.py` | checks options, story/stage transitions, sound RAM integrity, and Paula sample playback on the simulated Amiga |
| `tools/mockup.py` | the arcade picture within OCS colour limits |

## Checking the translation

    python3 -I tools/transz80.py roms build/game68k.s
    python3 tools/verify68k.py roms 20000              # attract mode
    python3 tools/fuzz68k.py roms 3000 1               # random play in each round
    python3 tools/fuzz68k.py roms 30000 1 whole        # whole games

Needs numpy, machine68k, vasmm68k_mot and vlink.

In lockstep mode the interrupt comes only while the main program waits for it, on both
sides; `ld a,r` (the game's random numbers) is replayed from the arcade side.
Runs with `types` make the arcade program itself crash for some types, because it
uses the type as an index elsewhere; the two sides then differ in how they crash.

## Building the disk

    cd amiga
    make            # build/rygar.adf, a boot floppy, and build/hd/rygar, a program for a hard drive
    make run        # and start it in fs-uae from a hard drive
    make run-adf    # or from the floppy
    make check      # compare the translated program and the sound with the arcade's, and check the controls
    make help       # all targets

The first build takes about six minutes: it plays the whole game for the palettes. Later ones
make only what changed. `make DEFS=...` passes defines to the C code; `-DSHOW_RATE` shows the
pictures a second. Program space is nearly full: the build says how much is left.

Needs the [AmigaPorts/m68k-amigaos-gcc](https://github.com/AmigaPorts/m68k-amigaos-gcc)
16.2 toolchain (which bundles `m68k-amigaos-gcc`, `vasmm68k_mot`, and `vlink`). `make`
automatically looks in `~/.local/opt/m68k-amigaos-gcc`, `~/.local/opt/amiga-gcc-16.2`,
`/opt/amiga`, or `PATH`; `make GCC=/path/to/m68k-amigaos-gcc` takes another one.
`vbcc` is optional: `make GCC=` compiles with it and its kick13 target, for a slower game.

Install the prebuilt Linux release tarball into `~/.local/opt/m68k-amigaos-gcc`:

```sh
mkdir -p ~/.local/opt/m68k-amigaos-gcc
curl -fsSL https://github.com/AmigaPorts/m68k-amigaos-gcc/releases/download/v16.2-rc29/m68k-amigaos-gcc-16.2-rc29-x86_64-linux.tar.xz \
  | tar -xJ -C ~/.local/opt/m68k-amigaos-gcc --strip-components=1
```

It boots on an A500 with 1 MB of chip memory. Joystick in port 2, or cursor keys, Ctrl (throw) and Alt or space (jump).
There are no coins: fire starts a game, and continues one while the countdown runs. 2 starts a game for two.

Up only aims and climbs; a second button (pin 9), Alt or space jumps. For joysticks with one button, the options can
make up jump as well. F1 opens them, also during a game, which waits meanwhile. The setting lasts until the Amiga is
turned off or reset.

## Display

Dual playfield: the background on its own playfield (8 colours) with hardware
parallax, the foreground and enemies on the other (7 colours). The copper changes both
every 16 lines. Rygar is made of hardware sprites.

## Sound

`audio.c` plays the arcade's own tracks: 9 of music and 9 of effects on 9 FM channels, 122
ticks a second. The loudest four go to Paula, effects first. Each FM instrument is up to four
looped waves and a volume table. Waves and samples lie where the Z80 code was, which nothing
reads after the translation.

## License

The original source code, tools, and documentation in this repository are
licensed under the [GNU General Public License v3.0](LICENSE) (`GPL-3.0`).
Third-party files that carry an explicit permissive license (such as
`tools/chips/z80.h`, under the zlib/libpng license) remain under their stated
terms.

*Rygar* and its original arcade ROMs, artwork, and audio remain the property of
their respective rights holders and are not included in this repository.
