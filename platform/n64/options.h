/*
 * The options: extras that are not in the SNES game, off by default, so that the game as it comes is the SNES's, but for the
 * flickering, reduced, and the display, 4:3 N64. The player finds them as OPTIONS on the file select, a screen of the game's own (engine
 * select_file.c, kFeatures0_OptionsScreen); in play there is no way to them. This holds what they are, puts them to use
 * and keeps them.
 *
 * Kept in cartridge SRAM between the two save slots' data (save.h, save_extra_*), apart from the game's own save RAM: the
 * three files share them, and a file copied or erased leaves them.
 */
#ifndef ZN_OPTIONS_H
#define ZN_OPTIONS_H

#include <stdbool.h>
#include <stdint.h>

/* The settings read and put to use; the display mode to start in (vmode if the payload gives one, not -1). After save_init.
 * Never in a recorded run: a replay plays the SNES's game. */
int opt_init(int vmode);
/* "Item switching: N64" chosen, three items as in the N64's Zeldas: C-left and C-right are item buttons as C-down is. */
bool opt_three_items(void);
/* After each frame's logic (ZeldaRunFrame): what the player changed on the screen, put to use and kept. */
void opt_frame(void);
/* A display mode chosen on the screen (-1: none), once. */
int opt_want_mode(void);
/* After each frame's logic: the Rumble Pak, by the sounds the game asked for. */
void opt_rumble(void);

#endif
