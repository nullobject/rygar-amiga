# rygar-amiga

Reverse engineering Tecmo's *Rygar* (1986 arcade) and porting it to the Amiga
OCS chipset — including a static Z80→MC68000 game-logic translator, all 27
playable rounds with story and attract mode, a 4-channel Paula FM + ADPCM audio
engine re-implemented from the arcade sound Z80, a dual-playfield copper-split
OCS renderer with hardware-sprite Rygar, and a single-disk bootable floppy and
hard-drive executable. The method follows that of `oscar-amiga`.

The arcade ROMs are **not** in this repository, nor is anything generated from
them (listings, translated assembly, converted graphics, audio tables,
recordings, or `.adf` images). Put the MAME `rygar` ROM set, unzipped, in
`roms/`.

## Target

An Amiga with the OCS/ECS chipset and **1 MB of chip RAM** (0 Slow/Fast RAM,
Kickstart 1.3): an A500 Plus, A600, or a late A500 whose trapdoor expansion is
switched to chip RAM. The display uses dual playfields (an 8-colour parallax
background and a 7-colour foreground whose enemies mix close colours 2×2, both
recoloured by the copper every 16 lines), hardware sprites for Rygar and his
Diskarmor shield, and 16-colour top and bottom HUD strips — double-buffered and
drawn at 25 fps with the translated arcade game logic running two 50 Hz ticks
per picture (626-raster-line budget).

## Quick Start

With the unzipped MAME `rygar` ROM set in `roms/` and the AmigaPorts
`m68k-amigaos-gcc` 16.2 toolchain ([below](#compilers)), Python 3 (`numpy`,
`machine68k`, `Pillow`), `fs-uae`, and `socat` (for `bench`) installed:

```sh
# Build the boot floppy (build/rygar.adf) and hard-drive executable (build/hd/rygar)
cd amiga && make -j

# Build and play in FS-UAE from the hard-drive folder (build/hd)
make run

# Or build and boot the single-disk floppy image (build/rygar.adf)
make run-adf

# Run the lockstep translation, audio, input, and engine verification suite
make check
```

The first build takes about six minutes because `tools/samples.py` plays
through all 27 rounds, temples, story, and demo states to solve per-round
copper palettes under `../out/samples/`. Later builds are incremental and only
rebuild what changed — use `make -j` for parallel builds, `make help` to list
all targets, and `make clean` to wipe `amiga/build/` and `../build/game68k.s`
while keeping `../out/samples/`.

### Compilers

The C is compiled with the full
[AmigaPorts/m68k-amigaos-gcc](https://github.com/AmigaPorts/m68k-amigaos-gcc)
16.2 toolchain (`-m68000 -fbaserel -ffreestanding -fno-builtin`, with `main.o`
at `-O2 -fno-gcse` and cold code at `-Os`), which bundles GCC 16.2,
`vasmm68k_mot`, `vlink`, and `vbcc`.

`make` automatically looks in `~/.local/opt/m68k-amigaos-gcc`,
`~/.local/opt/amiga-gcc-16.2`, `/opt/amiga`, or `PATH`; pass
`make GCC=/path/to/m68k-amigaos-gcc` to override.

Install the prebuilt Linux release tarball into `~/.local/opt/m68k-amigaos-gcc`:

```sh
mkdir -p ~/.local/opt/m68k-amigaos-gcc
curl -fsSL https://github.com/AmigaPorts/m68k-amigaos-gcc/releases/download/v16.2-rc29/m68k-amigaos-gcc-16.2-rc29-x86_64-linux.tar.xz \
  | tar -xJ -C ~/.local/opt/m68k-amigaos-gcc --strip-components=1
```

`make GCC=` compiles with `vbcc` (`+kick13`) instead. The pictures are the
same, but the game runs slower and leaves less program space free.

### Controls

There are no coins: pressing Fire starts a 1-player game from the title/attract
screens, skips the story intro on a second press, and continues while the
countdown is running.

| Input | Action |
| --- | --- |
| Joystick Port 2 / Arrow keys | Move, crouch (Down), aim & climb (Up) |
| Joy Button 1 / `Ctrl` | Throw Diskarmor / Start 1P / Skip story / Continue |
| Joy Button 2 (pin 9) / `Alt` / `Space` | Jump |
| `1` / `2` | Start 1-player / 2-player game (or skip story) |
| `F1` | Open / close Options screen (pauses game cleanly) |
| `P` | Pause / resume the game and its sound |
| `M` | Mute / unmute all sound |

By default, Up only aims and climbs so 2-button joysticks and keyboard play
accurately. For 1-button joysticks, press `F1` (including mid-game) and use
Left/Right to toggle **Up to Jump**; the setting persists until reset or power
off. Controls are polled every VBlank frame and fed step-by-step to the game so
rapid taps and releases are never dropped.

## Layout

- `tools/` — arcade analysis tools, board/sound emulators, Z80→68000 translator, and lockstep verifiers (Python 3, `numpy`, `machine68k`, `Pillow`)
  - `rygar_core.c`, `rygar_emu.py`, `chips/z80.h` — cycle-stepped Rygar main
    board emulator compiled on demand to `out/librygar.so`; runs, traces memory
    accesses, renders frames, and saves/restores states
  - `disz80.py`, `program.py` — Z80 disassembler and static control-flow,
    jump-table, stack-usage, and wait-point analysis
  - `transz80.py` — static Z80→MC68000 translator (`roms` → `build/game68k.s`)
    with register-mapped Z80 state, banked ROM support, and native 68000
    routines
  - `verify68k.py`, `fuzz68k.py` — run the translated 68000 code in lockstep
    against `rygar_emu.py` and compare all Z80 RAM, scroll registers, and sound
    commands every frame (attract mode, per-round random play, and whole 1P/2P
    games)
  - `sound_core.c`, `sound.py` — arcade sound board emulator (Z80 + YM3526 FM +
    MSM5205 ADPCM; compiles to `out/sound_core.so`)
  - `samples.py` — plays through all 27 rounds, temples, title/score screens,
    story, and sunset demo to capture machine states in `out/samples/` for
    offline palette solving
  - `maps.py`, `mockup.py` — level-stream inspection for all 27 rounds and OCS
    colour-limit picture mockups
- `amiga/` — the Amiga OCS engine, Paula audio driver, asset generators, and test/benchmark harnesses
  - `src/main.c` (with its parts in `src/draw/`), `src/ui.c`, `src/start.s`, `src/engine.h`, `src/hw.h` —
    bare-metal OCS engine: dual-playfield scrolling rings (`fg` + `bg`),
    16-line copper palette splits, contrast-keeping FG pen choice, soft 2×2 bob mixes, hardware-sprite
    Rygar & Diskarmor shield, sun-round backdrop layer, 16-colour top/bottom
    HUD, options screen, VBlank/CIA-A keyboard ISR, and hand-written 68000 hot
    paths (`_eight`, `_copy_longs`, `_diff_words`,
    `_blit_sprites`, `_convert`, `_sprite_list`)
  - `src/rt.s`, `src/verify_rt.s` — two-thread coroutine runtime (`game_start`,
    `game_tick`, `yield`, `ldir`, `lddr`) for the translated Z80 main loop and
    VBlank interrupt
  - `src/audio.c`, `src/audio.h`, `host/host.c` — re-implemented arcade sound
    driver (9 music + 9 effect tracks at 122 ticks/s) mapped dynamically onto
    4 Paula voices in VBlank, plus native host software-Paula harness for
    `checksound.py`
  - `src/boot.s`, `src/link.ld` — 1 KB AmigaDOS bootblock loader, AmigaDOS
    hard-drive launcher (`-DHD`), and fixed Chip RAM linker map
  - `tools/palettes.py`, `tools/packpal.py` — offline DP palette
    solver (6 steady foreground pens + 1 scenery-only per-row copper pen, plus
    8 per-row background pens) and C table packer
  - `tools/sounds.py` — converts arcade YM3526 FM instruments and MSM5205 ADPCM
    samples into Paula waves, volume tables, and `sound_chip.bin` (overlaid
    onto unused Z80 code bytes in Chip RAM)
  - `tools/mkadf.py` — assembles the full Chip RAM image, enforces code/BSS
    size ceilings, and builds `build/rygar.adf` and `build/hd/rygar`
  - `tools/sim.py`, `tools/bench.py` — bare-metal 68000 + minimal OCS simulator
    (side-by-side renders and profiling) and deterministic headless FS-UAE A500
    benchmark & regression gate (`make bench`)
  - `tools/checksound.py`, `tools/checkinput.py`, `tools/checkengine.py`,
    `tools/atlas.py` — automated tick-exact audio check + side-by-side WAV
    export, input-tap latency check, end-to-end engine regression suite, and
    Arcade-vs-Amiga visual comparison atlases (`make atlas`)

## Display & Sound

- **Dual playfield & copper splits:** Playfield 2 holds the scrolling parallax
  background (8 colours per 16-line band) and Playfield 1 holds the foreground,
  enemies, and text (6 steady pens shared across rows for bobs/text/trunks/temples
  plus 1 scenery-only per-row copper pen). Scenery is not dithered: a shade
  about halfway between two pens takes the one that keeps it apart from its
  neighbouring shades, so foliage, soil, and rock stay textured. Enemies mix
  two pens 2×2 for a shade in between, but only pens that are close or of
  nearly one hue, so the pattern stays soft. Rygar and his shield are drawn with Amiga hardware
  sprites, and sun rounds composite the rising sun behind the background.
- **Graded sky**: in the rounds listed in `SKY` in `palettes.py` (the 13 with open sky)
  the background's last two pens are the sky's. Each 16-line band fades from one
  to the other in a 4×4 pattern baked into the tiles, and the band below starts
  where it ended, so the per-band colour loads alone make a gradient.
- **4-channel Paula audio:** `audio.c` executes the arcade's own 9 music and 9
  effect tracks at 122 ticks/s, assigning the 4 loudest active channels to Paula
  with sound effects prioritised. Each YM3526 FM instrument is synthesised as
  up to 4 looped waveforms and a volume table, paired with MSM5205 ADPCM
  samples and zero-CPU boot-filled white noise. Waves and samples are packed
  into Chip RAM over the original Z80 code bytes that nothing reads after
  translation.

## Verification & Translation Checks

Run the full verification suite from `amiga/`:

```sh
cd amiga
make check          # verify68k (20k attract), checksound (59/59 + Paula), checkinput, checkengine
make check-fuzz     # quick lockstep fuzz smoke test across rounds 0, 3, and 2,000-step whole games
make check-builds   # build matrix (-DSHOW_RATE=2, -DBENCH, -DBENCH=2, vbcc, default GCC)
make check-all      # all of the above
make bench          # headless FS-UAE 1 MB Chip-only A500 benchmark & performance regression gate
make atlas          # Arcade-vs-Amiga sprite, tile/copper, temple, and stage atlases in ../out/atlas/
```

For deeper standalone translation, visual, or audio checks from the repo root:

```sh
python3 -I tools/transz80.py roms build/game68k.s
python3 tools/verify68k.py roms 20000                       # attract mode lockstep
python3 tools/fuzz68k.py roms 3000 1                        # random play in every round
python3 tools/fuzz68k.py roms 30000 1 whole                 # full 1P/2P games
python3 amiga/tools/sim.py roms 200 out/sim.png 0 20        # Amiga vs arcade frames (--demo N, --profile)
python3 amiga/tools/checksound.py roms 30 15 out/test_bgm   # side-by-side arcade vs Paula WAVs
```

In lockstep mode the interrupt fires only while the main program waits for it
on both sides, and `ld a,r` (the game's random source) is replayed from the
arcade side. (`fuzz68k.py ... types` forces rare enemy types that can crash the
original arcade program itself, where the two sides differ only in how they
crash.)

## Timing

A picture has two PAL video frames (**626 raster lines**) for two ticks of
translated game logic plus full OCS rendering. `make bench` (and
`amiga/tools/bench.py`) builds `-DBENCH`, which feeds deterministic inputs and
random numbers so every run plays the exact same game regardless of speed, runs
headless in FS-UAE on a stock **1 MB Chip RAM, 0 Slow RAM** A500 (Kickstart
1.3), and reads per-picture raster-line telemetry over the emulated serial
port.

On the stock A500 across the deterministic 6,000-picture `make bench` gate
(2,000 pictures each on rounds 0, 4, and 8):

| subset | pictures | game | drawing | total (avg) | in time (≤ 626 lines) |
| --- | ---: | ---: | ---: | ---: | ---: |
| all pictures (rounds 0, 4, 8) | 6,000 | 102 lines | 353 lines | 455 lines | 90% (93% 2-frame) |
| round 0, crowded (≥ 20 sprites) | 14 | 173 lines | 313 lines | 486 lines | 100% (25.0 fps) |
| round 4, crowded (≥ 20 sprites) | 327 | 186 lines | 387 lines | 574 lines | 75% (23.4 fps) |
| round 8, crowded (≥ 20 sprites) | 392 | 223 lines | 386 lines | 610 lines | 65% (22.7 fps) |

Use `bench.py --compare old.txt` to compare two builds on identical gameplay
frames, or `bench.py --pictures` (`-DBENCH=2`) to checksum the rendered
pictures and game RAM for bit-exact refactoring checks.

## Memory & Media

The entire game, translated Z80 program, arcade graphics ROMs, Paula audio
data, playfield rings, copper lists, and tile/bob caches fit inside a fixed
**1 MB Chip RAM** map (`amiga/src/hw.h`, `amiga/src/link.ld`):

| Chip RAM range | size | contents |
| --- | ---: | --- |
| `0x01000`–`0x1FFFF` | 124 KB | 68000 engine, translated Z80 code, palettes & sound tables (~1.6 KB free; tail reused for `text_pair`) |
| `0x20000`–`0x37FFF` | 96 KB | Banked + fixed Z80 ROMs (unused code ranges overlaid with `sound_chip.bin` waves & samples) |
| `0x38000`–`0x9FFFF` | 416 KB | Original arcade `char`, `fg`, `bg`, and `spr` graphics ROMs |
| `0xA0000`–`0xEC7FF` | 306 KB | Dual-playfield rings, copper lists, HUD, sun buffers, tile & bob pools |
| `0xEC800`–`0xFCFFF` | 66 KB | BSS variables (~0.6 KB free) |
| `0xFD000`–`0xFFFFF` | 12 KB | Engine and translated Z80 coroutine stacks |

- **Single-disk bootable floppy (`amiga/build/rygar.adf`):** 637 KB of 880 KB
  used; custom `DOS0` bootblock loads the 636 KB image directly into Chip RAM
  and takes over the machine. Boot in FS-UAE (`make run-adf`) or write to a
  real DD floppy with a Greaseweazle (`gw write --format amiga.amigados
  amiga/build/rygar.adf`).
- **Hard-drive executable (`amiga/build/hd/rygar`):** AmigaDOS hunk launcher
  embedding the identical Chip RAM payload in a single `MEMF_CHIP` hunk for
  booting from a Workbench/CLI hard drive (`make run`).
- **Useful `DEFS` build flags:**
  - `DEFS=-DSHOW_RATE` (or `-DSHOW_RATE=2`) — overlay live fps bar (and per-phase raster bars) on the HUD
  - `DEFS=-DBENCH` (or `-DBENCH=2`) — deterministic autoplay with serial raster-line telemetry (or picture/RAM checksums)
  - `DEFS="-DTEST_ROUND=n -DTEST_FG=n -DTEST_BG=n"` — warp directly to round `n` with invincibility (offsets from `fuzz68k.streams()`)

The MAME driver (`src/mame/tecmo/tecmo.cpp`) is the hardware reference.

## License

The original source code, tools, and documentation in this repository are
licensed under the [GNU General Public License v3.0](LICENSE) (`GPL-3.0`).
Third-party files that carry an explicit permissive license (such as
`tools/chips/z80.h`, under the zlib/libpng license) remain under their stated
terms.

*Rygar* and its original arcade ROMs, artwork, and audio remain the property of
their respective rights holders and are not included in this repository.
