// This file declares extensions to the base game
#ifndef ZELDA3_FEATURES_H_
#define ZELDA3_FEATURES_H_

#include "types.h"

// Special RAM locations that are unused but I use for compat things.
enum {
  kRam_APUI00 = 0x648,
  kRam_CrystalRotateCounter = 0x649,
  kRam_BugsFixed = 0x64a,
  kRam_Features0 = 0x64c,
};

enum {
  // Poly rendered uses correct speed
  kBugFix_PolyRenderer = 1,
  kBugFix_AncillaOverwrites = 1,
  kBugFix_Latest = 1,
};

// Enum values for kRam_Features0
enum {
  kFeatures0_ExtendScreen64 = 1,
  kFeatures0_SwitchLR = 2,
  kFeatures0_TurnWhileDashing = 4,
  kFeatures0_MirrorToDarkworld = 8,
  kFeatures0_CollectItemsWithSword = 16,
  kFeatures0_BreakPotsWithSword = 32,
  kFeatures0_DisableLowHealthBeep = 64,
  kFeatures0_SkipIntroOnKeypress = 128,
  kFeatures0_ShowMaxItemsInYellow = 256,
  kFeatures0_MoreActiveBombs = 512,

  // This is set for visual fixes that don't affect game behavior but will affect ram compare.
  kFeatures0_WidescreenVisualFixes = 1024,

  kFeatures0_CarryMoreRupees = 2048,

  kFeatures0_MiscBugFixes = 4096,

  kFeatures0_CancelBirdTravel = 8192,

  kFeatures0_GameChangingBugFixes = 16384,

  kFeatures0_SwitchLRLimit = 32768,

  kFeatures0_DimFlashes = 65536,

  // alttp64: g_zelda_item_step changes the item without the menu, and the menu can be reordered (Y held and a direction).
  kFeatures0_SwitchItemStep = 131072,

  // alttp64: the item menu says C, with an arrow down unless there are three items, where the SNES's Y was (hud.c).
  kFeatures0_N64ButtonLabels = 262144,

  // alttp64: three item buttons, C-down, C-left and C-right, put on in the item menu as in the N64's Zeldas (hud.c, ZeldaItemButtons; g_zelda_item_buttons).
  kFeatures0_CButtonItems = 524288,

  // alttp64: OPTIONS under ERASE PLAYER on the file select, and its screen (select_file.c). What is on it: g_zelda_options.
  kFeatures0_OptionsScreen = 1048576,

  // alttp64: the press that leaves the title for the file select counts at any moment of the intro and the story, and is kept
  // until they can be left (ending.c, attract.c).
  kFeatures0_SkipIntroAnytime = 2097152,
};

#define enhanced_features0 LE32(g_ram+0x64c)
#define ADDR_enhanced_features0 (g_ram+0x64c)
#define msu_curr_sample LE32(g_ram+0x650)
#define ADDR_msu_curr_sample (g_ram+0x650)
#define msu_volume (*(uint8*)(g_ram+0x654))
#define ADDR_msu_volume (g_ram+0x654)
#define msu_track (*(uint8*)(g_ram+0x655))
#define ADDR_msu_track (g_ram+0x655)
// 4x6 bytes. alttp64: in the save block's unused end (the game uses 0xF000-0xF406 and the checksum at 0xF4FE), so that the
// order is saved, loaded, copied and erased with its file. zelda3 has it at 0x225, which only a save state keeps.
#define hud_inventory_order ((uint8*)(g_ram + 0xF4D0))
#define ADDR_hud_inventory_order (g_ram + 0xF4D0)
// alttp64: the items on C-down, C-left and C-right (kFeatures0_CButtonItems), in the save block as well: the item's number
// (hud.h) in bits 4-0, a bottle's own (1-4) in bits 7-5; 0 none.
#define hud_c_items ((uint8*)(g_ram + 0xF4E8))
#define hud_cur_item_x (*(uint8*)(g_ram+0x656))
#define ADDR_hud_cur_item_x (g_ram+0x656)
#define hud_cur_item_l (*(uint8*)(g_ram+0x657))
#define ADDR_hud_cur_item_l (g_ram+0x657)
#define hud_cur_item_r (*(uint8*)(g_ram+0x658))
#define ADDR_hud_cur_item_r (g_ram+0x658)
#define intro_skip_asked (*(uint8*)(g_ram+0x659))    // alttp64: kFeatures0_SkipIntroAnytime



extern uint32 g_wanted_zelda_features;

// alttp64: with kFeatures0_SwitchItemStep, this frame's item change: -1 the one before, 1 the next, 0 none. Set before
// ZeldaRunFrame; only read while Link is under the player's control.
extern int8 g_zelda_item_step;

// alttp64: with kFeatures0_CButtonItems, the item buttons held: 1 C-down, 2 C-left, 4 C-right. Set before ZeldaRunFrame.
extern uint8 g_zelda_item_buttons;
int ZeldaItemButtons(int inputs);     // zelda_rtl.c's: the pad with Y as the game is to see it, that button's item equipped

// alttp64: with kFeatures0_OptionsScreen, the screen's rows, at most 6: capitals, digits and " '-.:!?", a name and its value 21
// characters together at most. Read each frame while the screen is up.
typedef struct ZeldaOption { const char *name, *value; } ZeldaOption;
extern const ZeldaOption *g_zelda_options;
extern int g_zelda_options_count;
// What the player changed in this frame: the row, and -1 the value before, 1 the next, 0 none. Read after ZeldaRunFrame.
extern int8 g_zelda_option_row, g_zelda_option_step;

// alttp64: Link's hair, a SNES colour (load_gfx.c); 0, the default: the game's pink. Set between frames: at once on Link.
extern uint16 g_zelda_hair_color;
void ZeldaSetHairColor(uint16 color);


#endif  // ZELDA3_FEATURES_H_
