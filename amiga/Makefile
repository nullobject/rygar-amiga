# Rygar for the Amiga (OCS): GNU tools for the 68000, fs-uae.
# Run `make help` for targets.
#
# Common overrides:
#   DEFS=...   extra C defines: -DSHOW_RATE (or =2), -DTEST_ROUND=n -DTEST_FG=n -DTEST_BG=n
#   OPT_main=... extra flags for main.c alone, such as -fno-inline-functions: a test disk hardly fits otherwise
#   CROSS=...  the prefix of the GNU tools
#   FSUAE_ARGS / KICK13

# m68k-linux-gnu (Debian) or m68k-elf (Arch's AUR). The Python tools read it too.
CROSS ?= $(if $(shell command -v m68k-linux-gnu-gcc),m68k-linux-gnu-,m68k-elf-)
export CROSS
PY ?= python3 -I
KICK13 ?= $(HOME)/Documents/FS-UAE/Kickstarts/kickstart-1.3.rom

# The target machine: an A500 with 1MB of chip RAM, Kickstart 1.3.
FSUAE_ARGS ?= --chip_memory=1024 --slow_memory=0

CFLAGS = -m68000 -O2 -fno-strict-aliasing -fomit-frame-pointer -ffreestanding -fno-builtin \
         -fleading-underscore -fno-pic -fno-tree-loop-distribute-patterns -Wall -Isrc

ADF = build/rygar.adf
OBJ = build/start.o build/main.o build/palettes.o build/audio.o build/sound_data.o
GAME = ../build/game68k.s
SAMPLES = ../out/samples/starts.pkl
EMU = ../tools/rygar_emu.py ../tools/rygar_core.c
ROMS = $(addprefix ../roms/,5.5p cpu_1f.bin cpu_4h.bin cpu_5j.bin cpu_5m.bin cpu_8k.bin \
         $(foreach x,b c e f g h j k l n o p,vid_6$x.bin))

.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

all: $(ADF)

$(ROMS):
	@echo "$@ is missing: put the ROM files of the MAME set rygar in roms/" >&2; exit 1

# Rebuild when DEFS, OPT_main or CROSS changes (make only sees timestamps otherwise).
build/defs.stamp: FORCE
	@mkdir -p build
	@echo '$(CROSS) $(OPT_main) $(DEFS)' | cmp -s - $@ || echo '$(CROSS) $(OPT_main) $(DEFS)' > $@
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
	$(CROSS)gcc $(CFLAGS) $(OPT_$*) $(DEFS) -c -o $@ $<

build/%.o: build/%.c $(wildcard src/*.h) build/defs.stamp
	$(CROSS)gcc $(CFLAGS) $(OPT_$*) $(DEFS) -c -o $@ $<

build/start_gas.s: tools/gas.py src/start.s src/rt.s $(GAME)
	@mkdir -p build
	$(PY) tools/gas.py $@ $(filter %.s,$^)

build/start.o: build/start_gas.s
	$(CROSS)as -m68000 --mri -o $@ $<

build/rygar.elf: $(OBJ) src/link.ld
	$(CROSS)ld -o $@ $(OBJ) -T src/link.ld
	$(CROSS)size $@

build/rygar.bin: build/rygar.elf
	$(CROSS)objcopy -O binary $< $@

$(ADF): tools/mkadf.py tools/gas.py ../tools/rygar_emu.py src/boot.s build/rygar.bin build/sound_chip.bin $(ROMS)
	$(PY) tools/mkadf.py ../roms build/rygar.bin src/boot.s $@

# ---- Running and checking ----
run: all
	SDL_VIDEODRIVER=x11 fs-uae --amiga_model=A500 --kickstart_file="$(KICK13)" --floppy_drive_0=$(ADF) --automatic_input_grab=0 $(FSUAE_ARGS)

# The translated program (attract mode) and the sound program next to the arcade's.
check: check-game check-sound

check-game: $(GAME)
	$(PY) ../tools/verify68k.py ../roms 20000

check-sound: build/sound_data.c build/sound_chip.bin
	$(PY) tools/checksound.py ../roms

# Leaves ../out, with the samples that take minutes to make.
clean:
	rm -rf build $(GAME)

help:
	@echo "Targets:"
	@echo "  all          Build the boot floppy, build/rygar.adf (default; the first time takes minutes)"
	@echo "  run          Build and boot it in fs-uae"
	@echo "  check        Compare the translated program and the sound with the arcade's"
	@echo "  check-game   Only the program (needs machine68k)"
	@echo "  check-sound  Only the sound"
	@echo "  clean        Remove what was built, but not the samples in ../out (the next build takes 2 minutes)"

.PHONY: all run check check-game check-sound clean help FORCE
