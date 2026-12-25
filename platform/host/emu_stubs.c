// Stands in for src/zelda_cpu_infra.c, the emulator cross-check, which the big-endian build leaves out. snes/cpu.c
// still refers to it through snes/snes.c and snes/dma.c, but the replay path never runs the emulated CPU, so reaching
// this is a bug.
#include <stdio.h>
#include <stdlib.h>

void HookedFunctionRts(int is_long) {
  (void)is_long;
  fprintf(stderr, "HookedFunctionRts: the emulated CPU ran, but the emulator cross-check is not built in\n");
  abort();
}
