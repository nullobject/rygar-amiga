# AGENTS.md

Guidance for coding agents working in `rygar-amiga` — a port of Tecmo's arcade game **Rygar** to a stock 1 MB Amiga 500 (OCS), built by statically translating the arcade Z80 program to 68000 assembly and pairing it with a custom OCS display and Paula audio engine.

## Repository Layout

- `tools/` — Arcade emulation, static analysis, Z80-to-68000 translator, and verification:
  - `rygar_core.c`, `rygar_emu.py` — Arcade board emulator (compiles on demand to `out/librygar.so`).
  - `disz80.py`, `program.py` — Z80 disassembler and control-flow / jump-table / wait-point analysis.
  - `transz80.py` — Static Z80-to-68000 translator (`roms` -> `build/game68k.s`).
  - `verify68k.py`, `fuzz68k.py` — Lockstep RAM/scroll/sound comparison of translated 68000 code against the arcade emulator.
  - `sound_core.c`, `sound.py` — Arcade sound board emulator (YM3526 + MSM5205; compiles to `out/sound_core.so`).
  - `samples.py` — Plays through all 27 rounds + screens + demo + story to capture states in `out/samples/` for palette generation.
  - `maps.py`, `mockup.py` — Level data inspection and OCS colour-limit mockups.
- `amiga/` — Amiga target build, engine, and target-side tools:
  - `Makefile` — Main build, run, and check entry point.
  - `src/hw.h` — Hardware register macros, fixed chip RAM memory map, compiler compatibility (`m68k-amigaos-gcc` and `vbcc`).
  - `src/boot.s` — Floppy boot block and AmigaDOS hard-drive launcher (`-DHD`).
  - `src/start.s` — Entry point (`_start`), Level 3 VBlank/keyboard ISR, and hand-written 68000 hot paths (`_eight`, `_copy_longs`, `_diff_words`, `_blit_sprites`, `_convert`, `_convert_bob`, `_convert_strip`, `_sprite_list`).
  - `src/rt.s`, `src/verify_rt.s` — Two-thread coroutine runtime (`game_start`, `game_tick`, `yield`, `ldir`, `lddr`) for the translated Z80 code.
  - `src/main.c` — OCS rendering engine: the shared state, the palettes that fade, `draw()` and `main()`. It includes the parts in `src/draw/`, so that the compiler sees one program: `colours.c` (arcade colours to pens), `layers.c` (tiles and the playfield rings), `sun.c`, `sprites.c` (bobs and hardware sprites), `text.c` (HUD and text) and `copper.c`.
  - `src/ui.c` — controls, options screen, ROM text patches and the `-DBENCH` harness.
  - `src/audio.c`, `src/audio.h` — Re-implemented arcade sound driver (9 music + 9 effect tracks at 122 ticks/s) mapped onto 4 Paula voices in VBlank.
  - `src/link.ld` — Linker script pinning `.text`/`.data` at `0x1000` and `.bss` at `0xEC800`.
  - `host/host.c`, `host/host.h` — Native host wrapper for `audio.c` with a software Paula model (used by `checksound.py`).
  - `tools/palettes.py`, `tools/packpal.py` — Offline palette solver (per-round, per-16-line-row colours) and C packer.
  - `tools/sounds.py` — Converts arcade FM instruments and ADPCM samples into Paula waves/envelopes (`sound_data.c`, `sound_chip.bin`).
  - `tools/mkadf.py` — Assembles the full chip RAM image, enforces code/BSS size ceilings, builds `build/rygar.adf` and `build/hd/rygar`.
  - `tools/sim.py` — Headless 68000 + minimal OCS simulator (`machine68k`) for side-by-side frame renders and profiling.
  - `tools/bench.py` — Deterministic headless FS-UAE benchmarking and visual checksum comparison (`-DBENCH` / `-DBENCH=2`).
  - `tools/checkadf.py` — Checks the floppy image and the hard-drive program that `mkadf.py` wrote (run by both workflows).
  - `tools/checksound.py` — Compares `audio.c` tick-for-tick against the arcade sound board, or renders side-by-side WAV files.
- Untracked / generated directories (all gitignored): `roms/`, `out/`, `build/`, `amiga/build/`.

## Hard Constraints & Invariants

1. **Never commit ROMs or derived artifacts.** `roms/` (MAME `rygar` set) and everything generated from it (`build/`, `out/`, `amiga/build/`, translated assembly, graphics, audio, disk images) must stay out of git.
2. **Target machine:** Stock PAL Amiga 500 (OCS), **1 MB Chip RAM, 0 Slow/Fast RAM**, Kickstart 1.3. Runs at 25 pictures/sec (2 arcade ticks per picture; budget is **626 raster lines per picture**).
3. **Strict memory map & size ceilings** (see `amiga/src/hw.h`, `amiga/src/link.ld`, `amiga/tools/mkadf.py`):
   - `0x01000`–`0x1FFFF`: Program code + data (**124 KB hard limit**; `mkadf.py` fails if exceeded and prints remaining bytes; `_text_end`..`0x20000` is also reused at runtime for one table of `text_pair`).
   - `0x20000`–`0x27FFF`: Banked Z80 ROM.
   - `0x28000`–`0x37FFF`: Fixed Z80 ROM (`IMAGE = 0x30000` is the midpoint so signed 16-bit offsets `n(a4)` address the full 64 KB Z80 space).
   - `0x38000`–`0x9FFFF`: Arcade graphics ROMs (`char`, `fg`, `bg`, `spr`).
   - `0xA0000`–`0xEC7FF`: Work memory (playfield rings, copper lists, sprite/bob/tile pools).
   - `0xEC800`–`0xFCFFF`: BSS (`_end` must not exceed `0xFD000`). `_SDA_BASE_` is `__bss_start + 0x7FFE` (`a4`-relative small data covers the first 64 KB; larger buffers must be marked `__far`).
   - `0xFD000`–`0xFFFFF`: Stacks (`STACK = 0xFE000`, `GSTACK = 0xFF000`).
   - `sound_chip.bin` overlays waves/samples onto unused Z80 code bytes in chip RAM; data ranges listed in `KEEP` in `amiga/tools/sounds.py` must not be overwritten.
4. **Dual-compiler C compatibility:** `amiga/src/` compiles with `m68k-amigaos-gcc` (GCC 16.2 default, `-m68000 -fbaserel -ffreestanding -fno-builtin`, `main.o` at `-O2 -fno-gcse`, rest at `-Os`) and optionally `vbcc` (`make GCC=`). Keep compiler-specific macros/intrinsics isolated in `amiga/src/hw.h`.
5. **68000 / OCS rules:**
   - C uses `a4` as `_SDA_BASE_`; any assembly entry point or ISR calling C (`_start`, `level3`, `sound_out`) must load `_SDA_BASE_` into `a4` (and preserve registers expected by the translated Z80 code).
   - Translated Z80 register ABI (`tools/transz80.py`): `d0.b`=A, `d1.w`=BC, `d2.w`=DE, `d3.w`=HL, `d6.w`=saved flags, `a2`/`a3`=IX/IY pointers into `IMAGE`, `a4`=`IMAGE` (`0x30000`), `a5`=banked ROM base.
   - Custom hardware registers (`HR`/`HP`) are write-only — never chain assignments like `HR(a) = HR(b) = v`.
   - Blitter nasty (`NASTY(1)`) is only enabled while the CPU is actively waiting on the blitter (`WAIT_BLIT()`).
   - Keep `amiga/src/main.c`, `amiga/src/draw/` and `amiga/src/start.s` struct layouts and calling conventions strictly aligned (e.g., `struct quick`, `_eight`, `_blit_sprites`, `_convert`).
6. **No performance regressions:** Changes to `main.c`, `draw/` or `start.s` should be measured with `amiga/tools/bench.py` against a baseline. Slowdowns in crowded fights are not acceptable.

## Build & Run Commands

Run `make` from `amiga/`:

```bash
cd amiga
make                  # Build build/rygar.adf and build/hd/rygar (first run takes ~6 min for out/samples)
make adf              # Build only build/rygar.adf
make run              # Build and launch in fs-uae from hard drive (build/hd)
make run-adf          # Build and boot floppy in fs-uae
make check            # Run check-game, check-sound, check-input and check-engine
make clean            # Clean amiga/build and ../build/game68k.s (keeps ../out/samples)
make help             # List targets and active compiler
```

Common `make` overrides:
- `DEFS="-DSHOW_RATE"` (or `-DSHOW_RATE=2`, `-DTEST_ROUND=n -DTEST_FG=n -DTEST_BG=n`) — triggers rebuild via `build/defs.stamp`.
- `GCC=/path/to/m68k-amigaos-gcc` or `GCC=` (empty selects `vbcc`).
- `OPT_main="..."` — extra flags for `main.o` only.
- `KICK13=/path/to/kickstart-1.3.rom`, `FSUAE_ARGS="..."`.

Toolchain requirements: AmigaPorts `m68k-amigaos-gcc` 16.2 SDK (default looks in `~/.local/opt/m68k-amigaos-gcc/bin`, `~/.local/opt/amiga-gcc-16.2/bin`, `/opt/amiga/bin`, then `PATH`; bundles `m68k-amigaos-gcc`, `vasmm68k_mot`, and `vlink`), `python3` (`numpy`, `machine68k`, `Pillow` for PNG previews), `gcc` (host), `fs-uae`, and `socat` (for `bench.py`). Note that `amiga/Makefile` invokes Python with `python3 -I`.

## Verification, Simulation & Benchmarking

Run the checks relevant to what you changed:

- **Translated Z80 code (`tools/transz80.py`, `program.py`, `disz80.py`, `amiga/src/rt.s`):**
  ```bash
  python3 -I tools/transz80.py roms build/game68k.s
  python3 tools/verify68k.py roms 20000          # attract mode lockstep check
  python3 tools/fuzz68k.py roms 3000 1           # random play in every round
  python3 tools/fuzz68k.py roms 30000 1 whole    # full 1P/2P games
  ```
- **Audio (`amiga/src/audio.c`, `amiga/tools/sounds.py`, `amiga/host/host.c`):**
  ```bash
  cd amiga && make check-sound
  # Export side-by-side WAVs for manual listening (command in hex):
  python3 amiga/tools/checksound.py roms 30 15 out/test_bgm
  ```
- **Palettes (`amiga/tools/palettes.py`, `amiga/tools/packpal.py`):**
  ```bash
  python3 -I amiga/tools/palettes.py roms amiga/build/palettes.bin out/palettes-preview.png
  cd amiga && make
  ```
  Notes on palettes: foreground uses 6 steady pens across all rows (shared by bobs, text, trunks, temples) + 1 scenery-only per-row copper pen (`WALLS` rounds and text-only screens use all 7 steady). The scenery-only slot in `usual` duplicates pen 0 so `main.c`'s strict-`<` `nearest()` never maps bobs or text to it. Always check remaining program space reported by `mkadf.py` after palette packing changes.
- **Visual simulation & profiling (`amiga/src/main.c`, `amiga/src/start.s`):**
  ```bash
  # Render Amiga vs arcade frames on bare 68000 (requires built amiga/build/rygar.bin):
  python3 amiga/tools/sim.py roms 200 out/sim.png 0 20 [--demo N] [--profile]
  ```
- **Cycle-accurate A500 benchmarking & pixel/RAM regression testing:**
  ```bash
  # Capture baseline on clean commit, then compare after changes:
  python3 amiga/tools/bench.py out/bench-base.txt --seconds 60 0 1 2
  python3 amiga/tools/bench.py out/bench-new.txt --seconds 60 --compare out/bench-base.txt 0 1 2
  # Verify rendered pictures & game RAM are identical across a refactor:
  python3 amiga/tools/bench.py out/pics-base.txt --pictures --seconds 240 0
  python3 amiga/tools/bench.py out/pics-new.txt --pictures --seconds 240 --compare out/pics-base.txt 0
  ```
- **Full quick sanity check before finishing:** `cd amiga && make && make check`.

## Coding Style

- Match the existing terse, direct style in C, 68000 assembly, and Python.
- Write concise comments explaining hardware quirks, invariants, and *why* a technique is used rather than restating code.
- Avoid introducing unnecessary abstractions or third-party dependencies; keep hot loops in `main.c` free of 32-bit multiplies/divides (use `MULU`, `DIVU`, `MODU`, `high`, `BACK`, `RECT` from `hw.h` / `main.c`).
