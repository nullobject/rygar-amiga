# Rygar for the Amiga (OCS): GCC 16.2 for AmigaOS (see README.md) or vbcc, vasmm68k_mot, vlink, fs-uae.
# Run `make help` for targets.
#
# Common overrides:
#   DEFS=...   extra C defines: -DSHOW_RATE (or =2), -DTEST_ROUND=n -DTEST_FG=n -DTEST_BG=n
#   GCC=...    the m68k-amigaos-gcc to compile with; empty (make GCC=) for vbcc and its kick13 configuration
#   OPT_main=... extra flags for main.c alone, after CFLAGS
#   FSUAE_ARGS / KICK13

PY ?= python3 -I
KICK13 ?= $(HOME)/Documents/FS-UAE/Kickstarts/kickstart-1.3.rom

# The target machine: an A500 with 1MB of chip RAM, Kickstart 1.3.
FSUAE_ARGS ?= --chip_memory=1024 --slow_memory=0

# Full AmigaPorts m68k-amigaos-gcc SDK (includes GCC 16.2, vasmm68k_mot, vlink).
# Pass GCC= (empty) to build with vbcc instead.
GCC ?= $(firstword \
         $(wildcard $(HOME)/.local/opt/m68k-amigaos-gcc/bin/m68k-amigaos-gcc) \
         $(wildcard $(HOME)/.local/opt/amiga-gcc-16.2/bin/m68k-amigaos-gcc) \
         $(wildcard /opt/amiga/bin/m68k-amigaos-gcc) \
         m68k-amigaos-gcc)
GCC_BIN := $(if $(findstring /,$(GCC)),$(dir $(GCC)),)
VASM ?= $(firstword $(wildcard $(GCC_BIN)vasmm68k_mot) vasmm68k_mot)
VLINK ?= $(firstword $(wildcard $(GCC_BIN)vlink) vlink)
export VASM VLINK

ifeq ($(GCC),)
CC68K = vc
# -O=895: -O2 without unrolling loops, there is no room for it. -sd: variables by way of a4, see start.s.
CFLAGS = +kick13 -c99 -cpu=68000 -O=895 -size -sd -no-alias-opt -Isrc
else
CC68K = $(GCC)
# -fbaserel: variables by way of a4, see start.s. Only main.c needs to be fast
CFLAGS = -m68000 -Os -fbaserel -fno-strict-aliasing -fomit-frame-pointer -ffreestanding -fno-builtin \
         -fno-tree-loop-distribute-patterns -Wall -Wshadow -Isrc
build/main.o: CFLAGS += -O2 -fno-gcse
endif

ADF = build/rygar.adf
HD = build/hd/rygar
OBJ = build/start.o build/main.o build/ui.o build/palettes.o build/audio.o build/sound_data.o
GAME = ../build/game68k.s
SAMPLES = ../out/samples/starts.pkl
EMU = ../tools/rygar_emu.py ../tools/rygar_core.c
ROMS = $(addprefix ../roms/,5.5p cpu_1f.bin cpu_4h.bin cpu_5j.bin cpu_5m.bin cpu_8k.bin \
         $(foreach x,b c e f g h j k l n o p,vid_6$x.bin))

.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

all: $(ADF) $(HD)

$(ROMS):
	@echo "$@ is missing: put the ROM files of the MAME set rygar in roms/" >&2; exit 1

# Rebuild when GCC, DEFS or OPT_main changes (make only sees timestamps otherwise).
build/defs.stamp: FORCE
	@command -v $(CC68K) > /dev/null || { echo "No C compiler: $(CC68K) not found. Install AmigaPorts m68k-amigaos-gcc (see README.md), or use make GCC=/path/to/m68k-amigaos-gcc, or make GCC= for vbcc" >&2; exit 1; }
	@mkdir -p build
	@echo 'GCC=$(GCC) $(OPT_main) $(DEFS)' | cmp -s - $@ || echo 'GCC=$(GCC) $(OPT_main) $(DEFS)' > $@
FORCE:

# ---- Made from the ROMs ----
$(GAME): ../tools/transz80.py ../tools/program.py ../tools/disz80.py ../tools/rygar_emu.py $(ROMS)
	@mkdir -p $(@D)
	$(PY) ../tools/transz80.py ../roms $@ > /dev/null

# The states that the palettes are made from: plays the whole game, which takes a few minutes.
# starts.pkl is the last file it writes.
$(SAMPLES): ../tools/samples.py $(EMU) $(ROMS)
	$(PY) ../tools/samples.py ../roms

build/palettes.bin: tools/palettes.py $(SAMPLES)
	@mkdir -p build
	$(PY) tools/palettes.py ../roms $@

build/palettes.c: tools/packpal.py build/palettes.bin
	$(PY) tools/packpal.py build/palettes.bin > $@

build/sound_data.c build/sound_chip.bin &: tools/sounds.py ../tools/sound.py ../tools/sound_core.c \
                                           ../tools/program.py ../tools/disz80.py ../tools/rygar_emu.py $(ROMS)
	@mkdir -p build
	$(PY) tools/sounds.py ../roms build > /dev/null

# ---- The program ----
build/%.o: src/%.c $(wildcard src/*.h) build/defs.stamp
	$(CC68K) $(CFLAGS) $(OPT_$*) $(DEFS) -c -o $@ $<

build/%.o: build/%.c $(wildcard src/*.h) build/defs.stamp
	$(CC68K) $(CFLAGS) $(OPT_$*) $(DEFS) -c -o $@ $<

# main.c includes these
build/main.o: $(wildcard src/draw/*.c)

# one source with the game in it: most calls are short ones then
build/start.o: src/start.s src/rt.s $(GAME) build/defs.stamp
	@mkdir -p build
	$(VASM) -quiet -m68000 -nowarn=2047 $(filter -DBENCH%,$(DEFS)) -Fhunk -Isrc -I../build -o $@ $<

# rygar.sym: the symbols, for mkadf.py and sim.py
build/rygar.bin build/rygar.sym &: $(OBJ) src/link.ld
	$(VLINK) -brawbin1 -T src/link.ld -symfile build/rygar.sym -M -o build/rygar.bin $(OBJ) > build/rygar.map

$(ADF) $(HD) &: tools/mkadf.py ../tools/rygar_emu.py src/boot.s build/rygar.bin build/rygar.sym build/sound_chip.bin $(ROMS)
	@mkdir -p build/hd/s
	@echo sys:rygar > build/hd/s/startup-sequence
	$(PY) tools/mkadf.py ../roms build/rygar.bin src/boot.s $(ADF) $(HD)

# ---- Running and checking ----
FSUAE = SDL_VIDEODRIVER=x11 fs-uae --amiga_model=A500 --kickstart_file="$(KICK13)" --automatic_input_grab=0

# from a hard drive, which is the folder build/hd
run: all
	$(FSUAE) --hard_drive_0=build/hd $(FSUAE_ARGS)

adf: $(ADF)

run-adf: adf
	$(FSUAE) --floppy_drive_0=$(ADF) $(FSUAE_ARGS)

# Regenerate Arcade-vs-Amiga visual sprite, tile/copper, temple, and stage atlases in ../out/atlas/ (pass ROUND=1..27 for specific rounds).
atlas: tools/atlas.py build/palettes.bin $(SAMPLES)
	$(PY) tools/atlas.py ../roms build/palettes.bin ../out/atlas $(ROUND)

# The translated program (attract mode), the sound program, controls, and engine transitions/audio.
check: check-game check-sound check-input check-engine

check-game: $(GAME)
	$(PY) ../tools/verify68k.py ../roms 20000

check-sound: build/sound_data.c build/sound_chip.bin
	$(PY) tools/checksound.py ../roms

# Taps fire and jump in several rhythms: the game has to see every push.
check-input: build/rygar.bin build/sound_chip.bin
	$(PY) tools/checkinput.py ../roms

# Checks options round-trip, story/stage transitions, fanfare, sound RAM integrity, Paula playback, HUD, pools, continue, sun.
check-engine: build/rygar.bin build/sound_chip.bin build/sound_data.c
	$(PY) tools/checkengine.py ../roms

# Quick gameplay fuzz smoke test (selected rounds + whole-game play).
check-fuzz: $(GAME)
	$(PY) ../tools/fuzz68k.py ../roms 500 1 0 3
	$(PY) ../tools/fuzz68k.py ../roms 2000 1 whole

# Verify optional build configurations (SHOW_RATE, BENCH, BENCH=2, and vbcc if installed), then restore default build.
check-builds:
	$(MAKE) DEFS="-DSHOW_RATE=2" adf
	$(MAKE) DEFS="-DBENCH" adf
	$(MAKE) DEFS="-DBENCH=2" adf
	@if command -v vc > /dev/null; then $(MAKE) GCC= adf; fi
	$(MAKE) all

BENCH_ROUNDS ?= 0 4 8
BENCH_STOP ?= 2000
BENCH_SECONDS ?= 180

# Headless FS-UAE 1 MB Chip-only A500 benchmark & performance regression gate (needs fs-uae, socat, KICK13).
bench: build/rygar.bin build/sound_chip.bin
	KICK13="$(KICK13)" $(PY) tools/bench.py build/bench.txt --stop-at $(BENCH_STOP) --seconds $(BENCH_SECONDS) \
		--min-pictures $(BENCH_STOP) --max-lines 520 --min-in-time 82 $(BENCH_ROUNDS)

check-all: check check-fuzz check-builds

# Leaves ../out, with the samples that take minutes to make.
clean:
	rm -rf build $(GAME)

help:
	@echo "Targets:"
	@echo "  all          Build the boot floppy, build/rygar.adf, and the program build/hd/rygar (default; the first time takes minutes)"
	@echo "  run          Build and start it in fs-uae from a hard drive"
	@echo "  run-adf      Build and boot the floppy in fs-uae"
	@echo "  atlas        Generate Arcade-vs-Amiga sprite, tile/copper, temple, and stage atlases in ../out/atlas/ (ROUND=n optional)"
	@echo "  check        Compare the translated program and the sound with the arcade's, and check the controls"
	@echo "  check-game   Only the program (needs machine68k)"
	@echo "  check-sound  Only the sound"
	@echo "  check-input  Tap fire and jump on the simulated Amiga: every push has to reach the game (needs machine68k)"
	@echo "  check-engine Check options, story/stage transitions, sound RAM integrity, Paula playback, HUD, pools, continue, sun"
	@echo "  check-fuzz   Quick lockstep fuzz smoke test across gameplay rounds and whole games"
	@echo "  check-builds Compile optional build matrix (-DSHOW_RATE=2, -DBENCH, -DBENCH=2, and vbcc if installed)"
	@echo "  bench        Run headless FS-UAE 1 MB Chip-only A500 benchmark & performance regression gate"
	@echo "  check-all    Run check, check-fuzz, and check-builds"
	@echo "  clean        Remove what was built, but not the samples in ../out (the next build takes 2 minutes)"
	@echo "Compiler: $(or $(GCC),vbcc). GCC=/path/to/m68k-amigaos-gcc chooses another, GCC= (empty) is vbcc"

.PHONY: all run adf run-adf atlas check check-game check-sound check-input check-engine check-fuzz check-builds bench check-all clean help FORCE
