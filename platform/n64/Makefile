# The console program (platform/n64/zelda_n64.h). Built by tools/build-n64.sh, which runs make in an object folder
# under the WSL home (building on /mnt/c is slow) and copies the ROM, ELF and map to build/n64/<name>/:
#   make -C ~/alttp64-build/n64/<opt> -f <repo>/platform/n64/Makefile ROM=<name> STAMP=<n> OPT=<-O2|-Os>
N64_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
REPO := $(abspath $(N64_DIR)/../..)
BUILD_DIR := $(CURDIR)
SOURCE_DIR := $(REPO)
ROM ?= zelda3
STAMP ?= 0
OPT ?= -O2
N64_ROM_TITLE = "alttp64"
N64_ROM_SAVETYPE = sram256k
include $(N64_INST)/include/n64.mk
include $(REPO)/snes64/n64/rsp/rspfix.mk

ENGINE := $(REPO)/engine

# Our own code: n64.mk's flags (-Wall -Werror), the engine's headers, the shim for its SDL and opus includes.
N64_CFLAGS += -I$(REPO)/snes64/n64 -I$(REPO)/platform -I$(ENGINE) -I$(REPO)/platform/host/shim

# File names in assertions and debug information start at the repository, so the ROM does not depend on where it is built.
SHORT_PATHS := -ffile-prefix-map=$(REPO)/=
N64_CFLAGS += $(SHORT_PATHS)
N64_ASFLAGS += $(SHORT_PATHS)

# The SNES chip models name three functions as libdragon does (snes/dma.c: dma_read, dma_write; snes/cart.c:
# cart_init). The engine's copies are renamed on its command line, so engine/ keeps upstream's text. Nothing outside
# engine/ calls them. tools/n64_symcheck.sh lists any other engine reference that resolves into libdragon.
ENGINE_RENAMES := -Ddma_read=snes_dma_read -Ddma_write=snes_dma_write -Dcart_init=snes_cart_init

# engine/ gets the flags of the big-endian build that passed every replay under qemu-mips (platform/host/Makefile,
# BE=1) in the N64's ABI: no -ffast-math (dsp.c resamples in float), no pattern fill of uninitialised locals
# (-ftrivial-auto-var-init), no warnings except the one that guards the little-endian views. engine_layout.h places
# the game's RAM in the data cache.
ENGINE_CFLAGS := -march=vr4300 -mtune=vr4300 -mabi=o64 -std=gnu17 -DN64 $(OPT) -g \
	-falign-functions=32 -ffunction-sections -fdata-sections \
	-I$(REPO)/platform/host/shim -I$(ENGINE) \
	-I$(N64_INCLUDEDIR)/newlib_overrides -I$(N64_INCLUDEDIR) -include ktls.h \
	-include $(N64_DIR)/engine_layout.h \
	-w -Werror=scalar-storage-order -MMD -MP $(ENGINE_RENAMES) $(SHORT_PATHS)

# The game sources without the SDL frontend (main.c, config.c) and the emulator cross-check.
ENGINE_SRCS := $(filter-out %/main.c %/config.c %/zelda_cpu_infra.c,\
	$(wildcard $(ENGINE)/src/*.c)) $(wildcard $(ENGINE)/snes/*.c)
ENGINE_OBJS := $(patsubst $(ENGINE)/%.c,$(BUILD_DIR)/engine/%.o,$(ENGINE_SRCS))

# The shorter stem wins over n64.mk's $(BUILD_DIR)/%.o rule.
$(BUILD_DIR)/engine/%.o: $(ENGINE)/%.c
	@mkdir -p $(dir $@)
	@echo "    [CC engine] $*.c"
	$(N64_CC) -c $(ENGINE_CFLAGS) -o $@ $<

N64 := $(BUILD_DIR)/snes64/n64
PLAT := $(BUILD_DIR)/platform/n64
S64R := $(BUILD_DIR)/snes64/render
OBJS := $(PLAT)/main.o $(PLAT)/glue.o $(PLAT)/game.o $(PLAT)/replay.o $(PLAT)/video.o $(PLAT)/early.o $(PLAT)/options.o \
	$(BUILD_DIR)/platform/ppu_capture.o $(BUILD_DIR)/platform/wide_view.o $(BUILD_DIR)/platform/dsp_glue.o \
	$(BUILD_DIR)/platform/dsp_convert.o $(BUILD_DIR)/snes64/audio/s64dsp.o \
	$(N64)/dsppost.o $(N64)/rsp/rsp_dsppost.fix.o $(N64)/dspvoices.o $(N64)/rsp/rsp_dspvoices.fix.o \
	$(N64)/link.o $(N64)/link_menu.o $(N64)/payload.o $(N64)/save.o $(N64)/frametime.o $(N64)/sndout.o \
	$(N64)/frametrace.o $(N64)/backend.o $(N64)/rdplist.o $(N64)/cmath.o $(N64)/rsp/rsp_cmath.fix.o $(N64)/rsp/rsp_cmathf.fix.o $(N64)/vramwatch.o \
	$(N64)/fade.o $(N64)/rsp/rsp_fade.fix.o $(N64)/cells.o $(N64)/rsp/rsp_cells.fix.o \
	$(S64R)/builder.o $(S64R)/plane.o $(S64R)/schedule.o $(S64R)/sprites.o $(S64R)/tiles.o $(S64R)/window.o \
	$(S64R)/fade.o \
	$(ENGINE_OBJS)

$(PLAT)/main.o: CFLAGS += -DBUILD_STAMP=$(STAMP)u
# The engine's views of the game's RAM (types.h, le16a_t), as in engine/, whose warnings are off.
$(BUILD_DIR)/platform/wide_view.o: CFLAGS += -Wno-array-bounds

# glue.c: relative "saves/..." paths to the payload, the game's SRAM writes to the cartridge, and the replay
# test's skipping of the renderer's pixel work on frames it does not check, and ppu_init: the PPU (video RAM) in
# the write watch of snes64/n64/vramwatch.c; ppu_write: the line capture copies a line when no register was written
# since the line above.
LDFLAGS += --wrap=fopen --wrap=ZeldaWriteSram --wrap=ppu_runLine --wrap=ppu_init --wrap=ppu_write
# The PPU step's line loop and the functions it calls kept together in the instruction cache (hot.ld).
LDFLAGS += --section-ordering-file=$(REPO)/platform/n64/hot.ld
# glue.c: the sound's time by step (the game's sound driver, the DSP, the output step).
LDFLAGS += --wrap=SpcPlayer_GenerateSamples
# dsp_glue.c: zelda3's DSP replaced by snes64/audio's (payload.cfg dsp=s64, the default), and timed.
LDFLAGS += --wrap=dsp_reset --wrap=dsp_write --wrap=dsp_read --wrap=dsp_run --wrap=dsp_getSamples --wrap=dsp_saveload

all: $(ROM).z64
$(BUILD_DIR)/$(ROM).elf: $(OBJS)

-include $(OBJS:.o=.d)

.PHONY: all
