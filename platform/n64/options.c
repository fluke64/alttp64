/* The options: see options.h. */
#include <libdragon.h>
#include <stdio.h>
#include <string.h>

#include "src/zelda_rtl.h"
#include "src/audio.h"
#include "src/features.h"

#include "link.h"
#include "options.h"
#include "save.h"
#include "zelda_n64.h"

/* The settings kept: a byte each, in this order (a new one goes last), 0 the default. The OLD_ ones are gone from the screen:
 * their bytes stay, unused (turn while dashing, sword picks up items, Link's tunic, "flashes", whose 0 was full: FLICKER's is
 * reduced, and a display whose 0 was 4:3 SNES: DISPLAY's is 4:3 N64). */
enum { HAIR, OLD_DASH, OLD_SWORD, BEEP, OLD_FLASH, RUMBLE, OLD_DISPLAY, BUTTONS, OLD_TUNIC, FLICKER, DISPLAY, SETTINGS };
static const uint8_t kOrder[] = { BUTTONS, HAIR, BEEP, FLICKER, RUMBLE, DISPLAY };       /* the rows on the screen */
enum { ROWS = sizeof(kOrder) };
enum { KEEP = 16 };
static const uint8_t kModes[] = { ZN_VIDEO_WIDE, ZN_VIDEO_43, ZN_VIDEO_87 };              /* DISPLAY's values */

static const struct {
    const char *name, *value[3];
    uint32_t feature;                   /* zelda3's own switch (engine features.h) */
    bool first;                         /* it belongs to the first value, not to the others */
} kRow[SETTINGS] = {
    [HAIR] = { "LINK'S HAIR", { "ORIGINAL", "AUBURN" }, 0 },
    [BEEP] = { "LOW HEALTH BEEP", { "ON", "OFF" }, kFeatures0_DisableLowHealthBeep },
    [FLICKER] = { "REDUCE FLICKERING", { "YES", "NO" }, kFeatures0_DimFlashes, true },
    [RUMBLE] = { "RUMBLE PAK", { "OFF", "ON" }, 0 },
    [DISPLAY] = { "DISPLAY", { "4:3 N64", "4:3 SNES", "8:7 SNES" }, 0 },
    [BUTTONS] = { "ITEM SWITCHING", { "SNES", "N64" }, kFeatures0_CButtonItems },
};
enum { kAuburn = 23 | 11 << 5 | 3 << 10 };      /* (189, 90, 24) */

static bool sOn;                        /* false in a recorded run: no options, nothing read or written */
static uint8_t sSet[KEEP];
static ZeldaOption sShown[ROWS];        /* what the game's screen shows */
static int values(int row) { return kRow[row].value[2] ? 3 : 2; }

static uint8_t display_of(int mode) {
    for (unsigned i = 0; i < sizeof(kModes); i++)
        if (kModes[i] == mode)
            return (uint8_t)i;
    return 0;
}

static int sWant = -1;
static int sShake;                      /* frames the motor still runs */

static void apply(void) {
    /* Always: L and R (game.c) change the item, and B moves items in the item menu, as its label says. */
    uint32_t f = kFeatures0_SwitchItemStep | kFeatures0_N64ButtonLabels | kFeatures0_OptionsScreen | kFeatures0_SkipIntroAnytime |
                 zn_wide_features();
    for (int i = 0; i < SETTINGS; i++)
        if ((sSet[i] != 0) != kRow[i].first)
            f |= kRow[i].feature;
    g_wanted_zelda_features = f;
    ZeldaSetHairColor(sSet[HAIR] ? kAuburn : 0);
}

static void show(void) {
    for (int i = 0; i < ROWS; i++)
        sShown[i] = (ZeldaOption) { kRow[kOrder[i]].name, kRow[kOrder[i]].value[sSet[kOrder[i]]] };
    g_zelda_options = sShown;
    g_zelda_options_count = ROWS;
}

static void changed(void) {
    show();
    if (save_extra_write(sSet, sizeof(sSet)) != 0)
        link_printf("B options: the settings did not read back");
}

int opt_init(int vmode) {
    sOn = true;
    uint8_t got[KEEP];
    if (save_extra_read(got, sizeof(got)))
        for (int i = 0; i < SETTINGS; i++)
            sSet[i] = got[i] < values(i) ? got[i] : 0;
    apply();
    if (vmode >= 0)
        sSet[DISPLAY] = display_of(vmode);
    show();
    return vmode >= 0 ? vmode : kModes[sSet[DISPLAY]];
}

bool opt_three_items(void) { return sSet[BUTTONS]; }

int opt_want_mode(void) {
    int m = sWant;
    sWant = -1;
    return m;
}

void opt_frame(void) {
    int step = g_zelda_option_step;
    g_zelda_option_step = 0;
    if (!sOn || !step)
        return;
    int row = kOrder[g_zelda_option_row], n = values(row);
    sSet[row] = (uint8_t)((sSet[row] + n + step) % n);
    apply();
    changed();
    if (row == DISPLAY)
        sWant = kModes[sSet[DISPLAY]];
    if (row == RUMBLE && sSet[RUMBLE])
        sShake = 20;                                    /* felt at once: it works */
}

void opt_rumble(void) {
    static bool running;
    if (!sOn)
        return;
    if (sSet[RUMBLE]) {
        int a = ZeldaSoundCommand(2) & 63, b = ZeldaSoundCommand(3) & 63;
        int n = a == 12 ? 24            /* a blast: bombs, bosses, Quake */
              : a == 38 ? 14            /* Link hurt */
              : b == 35 ? 12            /* the spin attack, a medallion's sword */
              : b == 3 ? 10             /* a dash into a wall */
              : 0;
        sShake = n > sShake ? n : sShake;
    } else {
        sShake = 0;
    }
    bool want = sShake > 0;
    sShake -= want;
    /* The controller is only written to when it changes; a stop is sent again until the pad says it holds. */
    if (want != running || (!want && joypad_get_rumble_active(JOYPAD_PORT_1))) {
        running = want;
        joypad_set_rumble_active(JOYPAD_PORT_1, want);
    }
}
