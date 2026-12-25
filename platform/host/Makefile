# Headless replay harness. Run in WSL from this folder:
#
#   make                         build against local/upstream (the oracle)       -> $(OUT)/upstream/harness
#   make VARIANT=engine          build against engine/                           -> $(OUT)/engine/harness
#   make SAN=1                   the same with ASan + UBSan                      -> $(OUT)/<variant>-san/harness
#   make CENSUS=1                census build (upstream; new renderer hooks)     -> $(OUT)/upstream-census/harness
#   make VARIANT=engine BE=1     big-endian MIPS, run under qemu-mips            -> $(OUT)/engine-be/harness
#   make VARIANT=engine SNAP=1   snapshot check: every frame redrawn from snes64/render/ppu_state.h
#                                                                                -> $(OUT)/engine-snap/harness
#   make VARIANT=engine S64DSP=1 the sound through snes64/audio's DSP             -> $(OUT)/engine-dsp/harness
#                                (with BE=1: big-endian MIPS                      -> $(OUT)/engine-dsp-be/harness)
#
# The big-endian build compiles with libdragon's GCC (the N64 compiler) in the 32-bit ABI, as MIPS II, against
# glibc's headers, and assembles and links with the Linux MIPS toolchain, so qemu-mips can run it. MIPS GCC 12.4
# and 14.2 fold little-endian reads of constant data in the wrong byte order; GCC 16.2 does not.
#
# Objects go under the WSL home (OUT), because building on /mnt/c is slow. Sources are read from the repo.
ROOT := $(abspath ../..)
VARIANT ?= upstream
ifeq ($(VARIANT),upstream)
SRC := $(ROOT)/local/upstream
else ifeq ($(VARIANT),engine)
SRC := $(ROOT)/engine
else
$(error VARIANT must be upstream or engine)
endif

OUT ?= $(HOME)/alttp64-build/host
SUFFIX := $(if $(SAN),-san)$(if $(CENSUS),-census)$(if $(S64DSP),-dsp)$(if $(BE),-be)$(if $(SNAP),-snap)
OBJDIR := $(OUT)/$(VARIANT)$(SUFFIX)

# Upstream builds with -O2 (its Makefile). -g changes no code. -MMD rebuilds an object when a header changes.
SANFLAGS := -fsanitize=address,undefined -fsanitize-recover=address
ifdef SAN
OPT := -O1 $(SANFLAGS) -fno-omit-frame-pointer
LDFLAGS := $(SANFLAGS)
else
OPT := -O2
LDFLAGS :=
endif

ifdef BE
ifdef SAN
$(error BE and SAN do not combine)
endif
N64_INST ?= /opt/libdragon
CC := $(N64_INST)/bin/mips64-elf-gcc
AS := mips-linux-gnu-as
LD := mips-linux-gnu-gcc -static
ARCHFLAGS := -EB -mabi=32 -march=mips2 -mtune=vr4300 -mno-abicalls -fno-pic -G0 -std=gnu17 \
             -nostdinc -isystem $(shell $(CC) -print-file-name=include) -isystem /usr/mips-linux-gnu/include
# No -w here: it would also silence the error below. Taking the address of a little-endian view's element, which
# would hand out a native pointer to little-endian data, must not compile.
WARNFLAGS := -Werror=scalar-storage-order -Wno-unused-result
else
CC := gcc
LD := gcc
ARCHFLAGS :=
WARNFLAGS := -w
endif

CFLAGS := $(OPT) -g $(ARCHFLAGS) $(WARNFLAGS) -MMD -MP -I $(CURDIR)/shim -I $(SRC) -I $(CURDIR) -I $(ROOT)/platform $(if $(CENSUS),-DCENSUS) $(if $(SNAP),-DSNAP) $(if $(S64DSP),-DS64DSP)
ifdef CENSUS
LDFLAGS += -Wl,--wrap=ppu_runLine -Wl,--wrap=dsp_cycle
endif

# The game sources without the SDL frontend (main.c, config.c).
GAME_SRCS := $(filter-out %/main.c %/config.c,$(wildcard $(SRC)/src/*.c)) \
             $(wildcard $(SRC)/snes/*.c)
ifdef BE
# The emulator cross-check (zelda_cpu_infra.c) is not part of the port; nothing in the replay
# path calls it. snes/dma.c still links against snes/snes.c, so the chip files stay.
GAME_SRCS := $(filter-out %/src/zelda_cpu_infra.c,$(GAME_SRCS))
endif
ifdef CENSUS
# census_ppu.c compiles snes/ppu.c itself, so it can reach the renderer's static helpers.
GAME_SRCS := $(filter-out %/snes/ppu.c,$(GAME_SRCS))
HOST_SRCS := harness.c census.c census_ppu.c
else
HOST_SRCS := harness.c $(if $(BE),emu_stubs.c)
endif
ifdef SNAP
ifdef BE
$(error SNAP is an x86 build)
endif
ifdef CENSUS
$(error SNAP and CENSUS both wrap ppu_runLine: build them apart)
endif
HOST_SRCS += snapshot_check.c
LDFLAGS += -Wl,--wrap=ppu_runLine -Wl,--wrap=PpuBeginDrawing -Wl,--wrap=ppu_write \
           -Wl,--wrap=Interrupt_NMI
endif

ifdef S64DSP
ifeq ($(VARIANT),upstream)
$(error S64DSP needs VARIANT=engine: upstream has no dsp_run)
endif
ifdef CENSUS
$(error S64DSP and CENSUS both wrap the DSP: build them apart)
endif
LDFLAGS += -Wl,--wrap=dsp_reset -Wl,--wrap=dsp_write -Wl,--wrap=dsp_read -Wl,--wrap=dsp_run \
           -Wl,--wrap=dsp_getSamples -Wl,--wrap=dsp_saveload
endif

GAME_OBJS := $(patsubst $(SRC)/%.c,$(OBJDIR)/game/%.o,$(GAME_SRCS))
# The shared renderer's PC model (snes64/render and snes64/host), in the snapshot build.
S64_SRCS := render/builder.c render/plane.c render/schedule.c render/sprites.c render/tiles.c render/window.c host/raster.c
S64_OBJS := $(if $(SNAP),$(patsubst %.c,$(OBJDIR)/s64/%.o,$(S64_SRCS))) $(if $(S64DSP),$(OBJDIR)/s64/audio/s64dsp.o)
HOST_OBJS := $(patsubst %.c,$(OBJDIR)/host/%.o,$(HOST_SRCS)) $(if $(SNAP),$(OBJDIR)/host/ppu_capture.o $(OBJDIR)/host/wide_view.o) \
             $(if $(S64DSP),$(OBJDIR)/host/dsp_glue.o $(OBJDIR)/host/dsp_convert.o) $(S64_OBJS)

$(OBJDIR)/harness: $(GAME_OBJS) $(HOST_OBJS)
	$(LD) $^ -o $@ $(LDFLAGS) -lm $(if $(BE),2>&1 | grep -v 'linking abicalls files with non-abicalls' || true)
	@test -f $@

ifdef BE
# Compile to assembly with GCC 16.2, then assemble with the Linux binutils, whose linker cannot read GCC 16.2's
# objects directly.
$(OBJDIR)/game/%.o: $(SRC)/%.c
	@mkdir -p $(dir $@)
	$(CC) -S $(CFLAGS) -MT $@ -MF $(@:.o=.d) $< -o $(@:.o=.s)
	$(AS) -EB -mabi=32 -march=mips2 -mno-shared $(@:.o=.s) -o $@

$(OBJDIR)/host/%.o: %.c census.h
	@mkdir -p $(dir $@)
	$(CC) -S $(CFLAGS) -MT $@ -MF $(@:.o=.d) $< -o $(@:.o=.s)
	$(AS) -EB -mabi=32 -march=mips2 -mno-shared $(@:.o=.s) -o $@
else
$(OBJDIR)/game/%.o: $(SRC)/%.c
	@mkdir -p $(dir $@)
	$(CC) -c $(CFLAGS) $< -o $@

$(OBJDIR)/host/%.o: %.c census.h
	@mkdir -p $(dir $@)
	$(CC) -c $(CFLAGS) $< -o $@
endif

# The game's glue to the shared renderer's input, shared with the N64 build (x86 only: SNAP refuses BE).
$(OBJDIR)/host/ppu_capture.o: $(ROOT)/platform/ppu_capture.c
	@mkdir -p $(dir $@)
	$(CC) -c $(CFLAGS) $< -o $@
$(OBJDIR)/host/wide_view.o: $(ROOT)/platform/wide_view.c
	@mkdir -p $(dir $@)
	$(CC) -c $(CFLAGS) $< -o $@

# The game's glue to the shared DSP (S64DSP) and its state conversion, shared with the N64 build; big-endian too.
S64FLAGS := $(OPT) -g -std=gnu17 -Wall -Wextra -Wno-unused-parameter -MMD -MP
ifdef BE
$(OBJDIR)/host/dsp_glue.o $(OBJDIR)/host/dsp_convert.o: $(OBJDIR)/host/%.o: $(ROOT)/platform/%.c
	@mkdir -p $(dir $@)
	$(CC) -S $(CFLAGS) -MT $@ -MF $(@:.o=.d) $< -o $(@:.o=.s)
	$(AS) -EB -mabi=32 -march=mips2 -mno-shared $(@:.o=.s) -o $@

# snes64/ knows no game: compiled with warnings on and without the game's include paths.
$(OBJDIR)/s64/%.o: $(ROOT)/snes64/%.c
	@mkdir -p $(dir $@)
	$(CC) -S $(ARCHFLAGS) $(S64FLAGS) -MT $@ -MF $(@:.o=.d) $< -o $(@:.o=.s)
	$(AS) -EB -mabi=32 -march=mips2 -mno-shared $(@:.o=.s) -o $@
else
$(OBJDIR)/host/dsp_glue.o $(OBJDIR)/host/dsp_convert.o: $(OBJDIR)/host/%.o: $(ROOT)/platform/%.c
	@mkdir -p $(dir $@)
	$(CC) -c $(CFLAGS) $< -o $@

# snes64/ knows no game: compiled with warnings on and without the game's include paths.
$(OBJDIR)/s64/%.o: $(ROOT)/snes64/%.c
	@mkdir -p $(dir $@)
	$(CC) -c $(S64FLAGS) $< -o $@
endif

-include $(GAME_OBJS:.o=.d) $(HOST_OBJS:.o=.d)

.PHONY: clean
clean:
	rm -rf $(OBJDIR)
