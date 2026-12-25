/*
 * The picture on the console: the reference renderer's 256x224 output, converted by the CPU into a framebuffer of
 * 240 lines, the 224 lines centred (rows 8-231) as a SNES shows them.
 *
 * Display modes. The game starts in ZN_VIDEO_WIDE (payload.cfg's vmode overrides it) and the options (options.h)
 * switch between the three; the link letter v N sets any mode.
 *
 *   ZN_VIDEO_43  "4:3 SNES": the image a SNES put on a TV. A SNES line shows 256 pixels at 5.369 MHz, 47.68 us; an
 *                NTSC N64 dot lasts 82.2 ns (VI clock 48.68 MHz / 4), so the SNES picture is 580 of the VI's 640
 *                dots (91%: TVs' overscan hid the rest), each pixel 2.27 dots wide. Sharp-bilinear: a 512-wide 16-bit
 *                buffer, every pixel written twice, through the VI's resampling filter onto 580 dots, so blending
 *                happens only where two pixels meet (one dot, part of each).
 *   ZN_VIDEO_87  "8:7 SNES": square pixels, as the SNES Classic's mode of that name. No filter, 512 dots:
 *                every pixel exactly 2 dots by 1 line. libdragon refuses an unfiltered 16-bit buffer this narrow
 *                (FILTERS_DISABLED, width <= 320: its issue #66), but the bug it avoids needs H_START < 128 (vi.c),
 *                and the 64-dot borders put H_START at 172.
 *   ZN_VIDEO_WIDE
 *                "4:3 N64": the same square pixels over the whole screen, 320 x 240 of the world
 *                (platform/wide_view.h). No filter, 600 dots: 300 of the columns, 20 black dots on each side
 *                (wide_vblank says why).
 *   0            the plain picture, the only one replay tests use: 256 wide, the filter across all 640 dots.
 *
 * Why not simpler: the VI's filter at 256 wide is soft; the full width stretches the picture 10% more than a SNES did,
 * and its columns come out unlike without a filter.
 */
#include <libdragon.h>
#include <stdio.h>
#include <string.h>
#include "frametime.h"
#include "frametrace.h"
#include "link.h"
#include "rdplist.h"
#include "zelda_n64.h"
#include "../wide_view.h"

enum { kW = 256, kH = 224, kFbH = 240, kTop = 8, kDots = 640, kSnesDots = 580 };

typedef struct {
    const char *name;
    int fb_w;           /* the framebuffer's width: 256, 512 with every pixel written twice, or the wide view's 320 */
    int out_w;          /* the picture's width in the VI's 640 dots a line */
    bool filter;        /* the VI's resampling filter on, or off (nearest) */
} vmode_t;

static const vmode_t kModes[ZN_VIDEO_MODES] = {
    [0] = { "256x224", 256, kDots, true },
    [ZN_VIDEO_43] = { "4:3 SNES", 512, kSnesDots, true },
    [ZN_VIDEO_87] = { "8:7 SNES", 256, 512, false },
    [ZN_VIDEO_WIDE] = { "4:3 N64", kWideW, kDots, false },
};

static int sMode = -1;

/*
 * One set of framebuffers for every mode, as large as the largest needs, allocated at boot and never freed; a change of
 * mode only changes how they are used (display_change): the three 245 KB buffers of "4:3 SNES" might not be found again
 * in the heap.
 *
 * libdragon applies the new settings at the retrace that puts up the first frame drawn after the change, from its vblank
 * handler; on_vblank, installed after it, runs next in the same interrupt, before the registers are written, and adds
 * what display_change cannot say: the picture's width on the line, and no filter at all.
 */
static const void *sBlackBorders[3];    /* borders_once */
static volatile int sSettle;    /* retraces still to look after a change */
/* The wide view on the line. Unfiltered at 320 x 16 bits the VI needs H_START at 128 or more, or an X_SCALE above 0x200 (libdragon's
 * issue #66). libdragon starts at 108 and takes 0x201; but over 640 dots that adds up to more than half a pixel: from dot 513 on
 * every pixel begins a dot early, and column 256 is one dot wide, not two. It stands still while the picture moves
 * under it: a seam four fifths across. No emulator picture from memory shows it. So: the exact scale from dot 128, 20
 * dots into the 640, the first kWideCutL columns not shown; and the last kWideCutR neither, so that the picture ends 20
 * dots before the 640 do, at 728: even on a display that shows all of them. kWideCutL * 2 bytes must stay a multiple of
 * 8: VI_ORIGIN takes no less. */
enum { kWideStart = 128, kWideEnd = kWideStart + 2 * (kWideW - kWideCutL - kWideCutR) };
volatile int g_zn_wide_exact = 1;   /* 0: libdragon's way, the seam (the link's letter w, to compare) */

static void wide_vblank(void) {     /* every retrace: libdragon's handler has just written its own again */
    if ((int)vi_read(VI_WIDTH) != kWideW)
        return;
    if (!g_zn_wide_exact) {
        vi_write(VI_H_VIDEO, VI_H_VIDEO_SET(108, 748));
        return;
    }
    vi_write_begin();
    vi_write(VI_H_VIDEO, VI_H_VIDEO_SET(kWideStart, kWideEnd));
    vi_write(VI_X_SCALE, 0x200);
    vi_write(VI_ORIGIN, (vi_read(VI_ORIGIN) & ~63u) + kWideCutL * 2);     /* (the framebuffers are aligned to 64) */
    vi_write_end();
}

static void on_vblank(void *arg) {
    (void)arg;
    if (sMode == ZN_VIDEO_WIDE)
        wide_vblank();
    if (sSettle <= 0 || sMode == ZN_VIDEO_WIDE)
        return;
    const vmode_t *v = &kModes[sMode];
    if ((int)vi_read(VI_WIDTH) != v->fb_w)
        return;                     /* the frames before the change are still going up */
    sSettle--;
    vi_write_begin();
    if (!v->filter) {
        vi_set_aa_mode(VI_AA_MODE_NONE);
        vi_set_divot(false);
        vi_set_dedither(false);
    }
    int side = kDots - v->out_w;
    vi_set_borders((vi_borders_t){ .left = side / 2, .right = side - side / 2, .up = 0, .down = 0 });
    vi_write_end();
}

static void set_mode(int m) {
    const vmode_t *v = &kModes[m];
    resolution_t res = { .width = v->fb_w, .height = kFbH, .interlaced = INTERLACE_OFF };
    if (sMode < 0) {
        resolution_t largest = { .width = 2 * kW, .height = kFbH, .interlaced = INTERLACE_OFF };
        display_init(largest, DEPTH_16_BPP, 3, GAMMA_NONE, FILTERS_RESAMPLE);
        vi_install_vblank_handler(on_vblank, NULL);
    } else {
        rspq_wait();                /* no RDP text still drawing */
        link_set_picture(NULL);
    }
    sSettle = 0;
    memset(sBlackBorders, 0, sizeof(sBlackBorders));
    display_change(res, DEPTH_16_BPP, 3, GAMMA_NONE, m == ZN_VIDEO_WIDE ? FILTERS_DISABLED : FILTERS_RESAMPLE);
    sMode = m;
    zn_wide_set(m == ZN_VIDEO_WIDE);
    sSettle = 30;
}

void zn_video_init(void) {
    set_mode(0);
    rdpq_init();
    rdpq_text_register_font(1, rdpq_font_load_builtin(FONT_BUILTIN_DEBUG_MONO));
}

int zn_video_current(void) { return sMode; }

void zn_video_mode(int m) {
    if (m < 0 || m >= ZN_VIDEO_MODES) {
        m = ZN_VIDEO_43;
    }
    if (m != sMode) {
        set_mode(m);
    }
    link_printf("B display mode %d: %s (framebuffer %d wide, %d dots, filter %s)", m, kModes[m].name, kModes[m].fb_w,
                kModes[m].out_w, kModes[m].filter ? "on" : "off");
}

/* libdragon's framebuffers are uncached (KSEG1): the CPU's stores reach RDRAM without a writeback. */
/* The link's picture command (F) sends the frame shown last: it stays untouched until two display_get()s later. */
static void finish(surface_t *fb, const char *const *lines, int nlines, int y0, bool wait) {
    if (nlines <= 0) {
        disable_interrupts();
        display_show(fb);
        ft_shown();                 /* pad to picture (frametime.h): in step with the display's queue */
        ftr_shown();
        enable_interrupts();
    } else {
        rdplist_release_hold();     /* nothing held behind the last SYNC_FULL (rdplist.h) */
        rdpq_attach(fb, NULL);
        for (int i = 0; i < nlines; i++) {
            rdpq_text_printf(NULL, 1, 4, y0 + i * 10, "%s", lines[i]);
        }
        if (wait) {
            rdpq_detach_wait();
            disable_interrupts();
            display_show(fb);
            ft_shown();
            ftr_shown();
            enable_interrupts();
        } else {
            rdpq_detach_show();
        }
    }
    link_set_picture(fb);
}

/* The framebuffers whose rows above and below the picture are black already, in the mode there is (0: none). Only the
 * picture's 224 rows are drawn in a frame (the label too is inside them), so those rows keep: clearing them each frame,
 * 16 KB of uncached stores in "4:3 SNES", would take the CPU 1.04 ms. */
static void borders(surface_t *fb) {
    memset(fb->buffer, 0, fb->stride * kTop);
    memset((uint8_t *)fb->buffer + fb->stride * (kTop + kH), 0, fb->stride * (kFbH - kTop - kH));
}

static void borders_once(surface_t *fb) {
    for (int i = 0; i < 3; i++) {
        if (sBlackBorders[i] == fb->buffer)
            return;
        if (!sBlackBorders[i]) {
            borders(fb);
            sBlackBorders[i] = fb->buffer;
            return;
        }
    }
    borders(fb);                                    /* (a fourth: not with three framebuffers) */
}

/* Text over the picture sits near its bottom, above the lower border. */
static int text_top(int nlines) { return kTop + kH - 4 - 10 * (nlines - 1); }

static uint32_t *row_of(surface_t *fb, int y) { return (uint32_t *)((uint8_t *)fb->buffer + fb->stride * (kTop + y)); }

/* 0x00RRGGBB to RGBA5551 */
static inline uint32_t rgb_to_16(uint32_t a) {
    return ((a >> 8) & 0xF800) | ((a >> 5) & 0x07C0) | ((a >> 2) & 0x003E) | 1;
}

void zn_show_rgb(const uint32_t *pixels, const char *const *lines, int nlines) {
    surface_t *fb = display_get();
    borders(fb);
    bool twice = kModes[sMode].fb_w == 2 * kW;
    for (int y = 0; y < kH; y++) {
        const uint32_t *s = pixels + y * kW;
        uint32_t *d = row_of(fb, y);
        if (twice) {
            for (int x = 0; x < kW; x++) {
                uint32_t p = rgb_to_16(s[x]);
                d[x] = p << 16 | p;
            }
        } else {
            for (int x = 0; x < kW; x += 2) {
                d[x >> 1] = rgb_to_16(s[x]) << 16 | rgb_to_16(s[x + 1]);
            }
        }
    }
    finish(fb, lines, nlines, text_top(nlines), false);
}

void zn_fb_begin(zn_fb_t *f) {
    const vmode_t *v = &kModes[sMode];
    f->fb = display_get();
    if (sMode == ZN_VIDEO_WIDE) {
        f->twice = false;
        f->shown = surface_make_sub(f->fb, 0, 0, kWideW, kFbH);
        return;
    }
    borders_once(f->fb);
    f->twice = v->fb_w == 2 * kW;
    f->shown = surface_make_sub(f->fb, 0, kTop, v->fb_w, kH);
}

void zn_fb_show_now(zn_fb_t *f, uint32_t pad_read, uint32_t frame, bool in_vi) {
    disable_interrupts();
    display_show(f->fb);
    bool up_now = in_vi && ft_shown_in_vi(pad_read);
    if (!in_vi)
        ft_shown_pad(pad_read);
    ftr_shown_frame(frame, up_now);
    enable_interrupts();
    link_set_picture(f->fb);
}

void zn_fb_show(zn_fb_t *f) {
    /* The label's text is waited for: the shared renderer queues its next frame at once, and RDP work held behind
     * a SYNC_FULL before a hand-built list hangs the console's RDP. */
    finish(f->fb, NULL, 0, 0, true);
}

/* The replay test's 15-bit pictures (SNES order, 0BBBBBGGGGGRRRRR): mode 0 only. */
void zn_show_15(const uint16_t *pix15, const char *const *lines, int nlines) {
    assertf(sMode == 0, "zn_show_15 draws display mode 0 only");
    surface_t *fb = display_get();
    borders(fb);
    for (int y = 0; y < kH; y++) {
        const uint16_t *s = pix15 + y * kW;
        uint32_t *d = row_of(fb, y);
        for (int x = 0; x < kW; x += 2) {
            uint32_t a = s[x], b = s[x + 1];
            uint32_t pa = (a & 31) << 11 | (a & (31 << 5)) << 1 | (a >> 9 & 0x3E) | 1;
            uint32_t pb = (b & 31) << 11 | (b & (31 << 5)) << 1 | (b >> 9 & 0x3E) | 1;
            d[x >> 1] = pa << 16 | pb;
        }
    }
    finish(fb, lines, nlines, text_top(nlines), false);
}

void zn_show_text(const char *const *lines, int nlines) {
    surface_t *fb = display_get();
    memset(sBlackBorders, 0, sizeof(sBlackBorders));    /* the text may go anywhere */
    memset(fb->buffer, 0, fb->stride * kFbH);
    finish(fb, lines, nlines, 14, false);
}
