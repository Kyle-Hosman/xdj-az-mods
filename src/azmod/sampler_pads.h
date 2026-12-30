/* SPDX-License-Identifier: GPL-3.0-only */
/* sampler_pads.h: the Sampler's decisions that need no EP147 state, kept apart so the unit
 * tests run this exact text (sampler_pads.c and bus_interpose.c call these).
 *
 * The Sampler owns the KEY SHIFT pad page (EP147 pad mode 8, PadKeyShiftWidget) while it is on.
 * Each pad plays its sample of the selected bank, one-shot; azstem (sampler.c) mixes the audio. */
#ifndef AZMOD_SAMPLER_PADS_H
#define AZMOD_SAMPLER_PADS_H

#define SMP_KEYSHIFT_MODE 8 /* EP147's pad mode for KEY SHIFT (DG_KEYSHIFT_ENUM) */

/* Is this side's pad page the Sampler's? `fresh` is pad_mode_fresh()'s answer for the deck the
 * side drives: > 0 = EP147's mode + 1, published after this side's last mode-button edge;
 * 0 = not committed (a mode button is down, or was released moments ago); < 0 = stale (EP147
 * has not published the mode since that edge: off the deck screen). `mode_down`: a mode button
 * on this side is held. `last`: this function's previous answer for the side.
 *
 * Only EP147's own fresh answer can say KEY SHIFT: the mode button's bus bit is the same for
 * SLIP LOOP and KEY SHIFT, so a stale or uncommitted mode is not the Sampler's and the pads stay
 * native. While a mode button is held EP147 has not changed mode yet (it does on the release),
 * so the last answer stands. */
static inline int smp_page_answer(int fresh, int mode_down, int last) {
    if (fresh > 0)
        return fresh - 1 == SMP_KEYSHIFT_MODE;
    if (fresh == 0 && mode_down)
        return last ? 1 : 0;
    return 0;
}

/* A pad the Sampler took stays its own until it is let go. Without this, a pad still held when
 * the page changes (another mode button, or the Sampler turned off) would reach EP147 as a new
 * press in the new mode, and in HOT CUE that sets a cue. `held`: the pads taken so far on this
 * side; `page`: the side shows the Sampler now. Returns the new `held`: the bits to keep from
 * EP147 on this frame. */
static inline unsigned smp_pads_held(unsigned held, unsigned padbits, int page) {
    return page ? padbits & 0xFFu : held & padbits;
}

/* Pads 1-8, {R,G,B} linear light (the LED frame's encoding: pad_palette.h): red, yellow, green,
 * cyan, blue, violet, magenta, white. The hues are far enough apart to stay different at the
 * LED's dim level, where each channel has only the steps 0..12: no orange, which rounds to red
 * there, and a yellow held toward green so that it does not read as orange. */
static const unsigned char SMP_PAD_RGB[8][3] = {
    {0xFF, 0x00, 0x00},
    {0xD0, 0xFF, 0x00},
    {0x00, 0xFF, 0x00},
    {0x00, 0xDE, 0xFF},
    {0x00, 0x0A, 0xFF},
    {0x8C, 0x00, 0xFF},
    {0xFF, 0x00, 0xA1},
    {0xFF, 0xFF, 0xFF},
};

/* One pad's LED cell {R,G,B} for `state` (azstem_sampler_state(): bits 0-7 loaded, bits 8-15
 * sounding): a pad whose sample is sounding lit at full, a pad with a sample dim (EP147's own
 * dim level, 12/255 of the hue), a pad with no sample dark. */
static inline void smp_led_cell(int i, unsigned state, unsigned char rgb[3]) {
    int loaded = (state >> i) & 1u, sounding = (state >> (8 + i)) & 1u;
    for (int c = 0; c < 3; c++) {
        unsigned v = SMP_PAD_RGB[i][c];
        rgb[c] = (unsigned char) (sounding && loaded ? v : loaded ? (v * 12u + 127u) / 255u
                                                                  : 0u);
    }
}

/* Write the eight pad cells of one side's LED block `pb` (4 bytes per pad, {R,G,B,-}). */
static inline void smp_led_pads(unsigned char *pb, unsigned state) {
    for (int i = 0; i < 8; i++)
        smp_led_cell(i, state, pb + i * 4);
}

/* The KEY SHIFT tile art index for pad `slot` (0..7) while the Sampler is on and its labeled
 * tiles (below) cannot be shown: EP147's own plain pad, with no key-shift label. The KEY SHIFT
 * ImagesComponent holds nine {down, normal} pairs, the eight pads and then a blank one (used
 * for a disabled pad): entry 16 is the blank pad pressed (an outline), 17 the blank pad at
 * rest. A sounding pad shows pressed. */
#define SMP_TILE_ART_COUNT 18
#define SMP_TILE_BLANK_DOWN 16
#define SMP_TILE_BLANK 17
static inline int smp_tile_index(int slot, unsigned state) {
    if (slot < 0 || slot > 7)
        return -1;
    int loaded = (state >> slot) & 1u, sounding = (state >> (8 + slot)) & 1u;
    return loaded && sounding ? SMP_TILE_BLANK_DOWN : SMP_TILE_BLANK;
}

/* ---- the tiles: SAMPLE 1 .. SAMPLE 8 in the pad's own color ----
 * Each tile shows one of three images of its pad, by the pad's state: empty, loaded or
 * sounding. The images are the smptile.h labels (EP147's own glyphs; a pixel is one of the 16
 * ink levels of a native tile) with their palette rewritten. The tile has the hue of its LED:
 * full while sounding, and while loaded brighter than the LED's dim level, where the screen
 * could not tell the eight hues apart. */
#include "smptile.h" /* the labels: SMP_LABEL_1 .. SMP_LABEL_8 */
/* Pad `slot`'s label (SAMPLE slot+1) and its size; NULL and 0 for an unknown pad. */
static inline const unsigned char *smp_label(int slot, unsigned long *len) {
    static const unsigned char *const lab[8] = {SMP_LABEL_1, SMP_LABEL_2, SMP_LABEL_3,
                                                SMP_LABEL_4, SMP_LABEL_5, SMP_LABEL_6,
                                                SMP_LABEL_7, SMP_LABEL_8};
    static const unsigned long n[8] = {sizeof SMP_LABEL_1, sizeof SMP_LABEL_2,
                                       sizeof SMP_LABEL_3, sizeof SMP_LABEL_4,
                                       sizeof SMP_LABEL_5, sizeof SMP_LABEL_6,
                                       sizeof SMP_LABEL_7, sizeof SMP_LABEL_8};
    if (slot < 0 || slot > 7) {
        *len = 0;
        return 0;
    }
    *len = n[slot];
    return lab[slot];
}
#define SMP_TILE_EMPTY 0
#define SMP_TILE_LOADED 1
#define SMP_TILE_SOUNDING 2
#define SMP_TILE_STATES 3
static inline int smp_tile_state(int slot, unsigned state) {
    unsigned char c[3];
    smp_led_cell(slot, state, c);
    if (!(c[0] | c[1] | c[2]))
        return SMP_TILE_EMPTY;
    return (state >> (8 + slot)) & 1u ? SMP_TILE_SOUNDING : SMP_TILE_LOADED;
}
/* A state word that puts pad `slot` in tile state `st` (for building that state's image). */
static inline unsigned smp_tile_state_word(int slot, int st) {
    return st == SMP_TILE_EMPTY ? 0u
                                : (1u << slot) | (st == SMP_TILE_SOUNDING ? 1u << (8 + slot) : 0u);
}

/* LED bytes are linear light (pad_palette.h); a screen pixel is sRGB. round(255 * the sRGB
 * transfer function of v/255), v = 0..255. */
/* clang-format off */
static const unsigned char SMP_LIN2SRGB[256] = {
      0,  13,  22,  28,  34,  38,  42,  46,  50,  53,  56,  59,  61,  64,  66,  69,
     71,  73,  75,  77,  79,  81,  83,  85,  86,  88,  90,  92,  93,  95,  96,  98,
     99, 101, 102, 104, 105, 106, 108, 109, 110, 112, 113, 114, 115, 117, 118, 119,
    120, 121, 122, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136,
    137, 138, 139, 140, 141, 142, 143, 144, 145, 146, 147, 148, 148, 149, 150, 151,
    152, 153, 154, 155, 155, 156, 157, 158, 159, 159, 160, 161, 162, 163, 163, 164,
    165, 166, 167, 167, 168, 169, 170, 170, 171, 172, 173, 173, 174, 175, 175, 176,
    177, 178, 178, 179, 180, 180, 181, 182, 182, 183, 184, 185, 185, 186, 187, 187,
    188, 189, 189, 190, 190, 191, 192, 192, 193, 194, 194, 195, 196, 196, 197, 197,
    198, 199, 199, 200, 200, 201, 202, 202, 203, 203, 204, 205, 205, 206, 206, 207,
    208, 208, 209, 209, 210, 210, 211, 212, 212, 213, 213, 214, 214, 215, 215, 216,
    216, 217, 218, 218, 219, 219, 220, 220, 221, 221, 222, 222, 223, 223, 224, 224,
    225, 226, 226, 227, 227, 228, 228, 229, 229, 230, 230, 231, 231, 232, 232, 233,
    233, 234, 234, 235, 235, 236, 236, 237, 237, 238, 238, 238, 239, 239, 240, 240,
    241, 241, 242, 242, 243, 243, 244, 244, 245, 245, 246, 246, 246, 247, 247, 248,
    248, 249, 249, 250, 250, 251, 251, 251, 252, 252, 253, 253, 254, 254, 255, 255,
};
/* clang-format on */
/* A native pad tile: ground gray 35, ink white; its 16 ink levels are 35 + SMP_INK_LEVEL[k]
 * (35, 62, 83 ... 255: every gray in EP147's own KEY SHIFT art). */
#define SMP_TILE_GROUND 35
static const unsigned char SMP_INK_LEVEL[16] = {0, 27, 48, 67, 84, 99, 114, 128,
                                                141, 153, 165, 177, 188, 199, 210, 220};
#define SMP_INK_FULL 220
/* A loaded pad's tile: its hue at this level, linear light out of 255. */
#define SMP_TILE_DIM 40
/* The ground and ink of pad `slot`'s tile in state `st`. Ground = the pad's hue on the screen,
 * at SMP_TILE_DIM while loaded and full while sounding; an empty pad is EP147's own unlit tile
 * (gray 35), its label at half strength (EP147's disabled look: the label's color with its alpha
 * halved). Ink = white, or the native ground gray where that reads better on a bright ground
 * (WCAG contrast of the two, from the ground's linear values: dark ink when luminance > 0.215). */
static inline void smp_tile_colors(int slot, int st, unsigned char ground[3], unsigned char ink[3]) {
    if (st == SMP_TILE_EMPTY || slot < 0 || slot > 7) {
        for (int c = 0; c < 3; c++) {
            ground[c] = SMP_TILE_GROUND;
            ink[c] = SMP_TILE_GROUND + (255 - SMP_TILE_GROUND) / 2;
        }
        return;
    }
    unsigned char lin[3];
    for (int c = 0; c < 3; c++) {
        unsigned v = SMP_PAD_RGB[slot][c];
        lin[c] = (unsigned char) (st == SMP_TILE_SOUNDING ? v : (v * SMP_TILE_DIM + 127u) / 255u);
    }
    unsigned lum = 2126u * lin[0] + 7152u * lin[1] + 722u * lin[2]; /* 255 * 10000 = 1.0 */
    for (int c = 0; c < 3; c++) {
        ground[c] = SMP_LIN2SRGB[lin[c]];
        ink[c] = lum > 548250u ? SMP_TILE_GROUND : 255;
    }
    /* The Day theme darkens a ground it takes for gray (channels within 12 of each other) and
     * would leave the dark label unreadable on it, so a sounding white pad is a cool white. */
    if (st == SMP_TILE_SOUNDING && ground[0] == 255 && ground[1] == 255 && ground[2] == 255) {
        ground[0] = 232;
        ground[1] = 243;
    }
}
/* The 16-entry palette (48 bytes, RGB) of a label drawn with this ground and ink: level k is
 * the native blend weight of that level, ground to ink. */
static inline void smp_tile_palette(const unsigned char ground[3], const unsigned char ink[3],
                                    unsigned char pal[48]) {
    for (int k = 0; k < 16; k++)
        for (int c = 0; c < 3; c++) {
            int g = ground[c], d = (int) ink[c] - g;
            pal[k * 3 + c] = (unsigned char) (g + (d * SMP_INK_LEVEL[k] + (d < 0 ? -110 : 110)) /
                                                      SMP_INK_FULL);
        }
}
/* CRC-32 (ISO-HDLC, as PNG chunks carry it), bitwise. */
static inline unsigned smp_crc32(const unsigned char *p, unsigned long n) {
    unsigned crc = 0xFFFFFFFFu;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
/* Copy label PNG `src` (n bytes, from smptile.h) to `out` with pad `slot`'s colors for state
 * `st`. The labels are 4-bit indexed with the 16-entry PLTE chunk right after IHDR (bytes
 * 33..92); anything else is refused (0) and nothing is drawn from it. */
#define SMP_PLTE_AT 33
static inline int smp_tile_png(const unsigned char *src, unsigned long n, int slot, int st,
                               unsigned char *out, unsigned long cap) {
    static const unsigned char head[8] = {0, 0, 0, 48, 'P', 'L', 'T', 'E'};
    if (slot < 0 || slot > 7 || st < 0 || st >= SMP_TILE_STATES || n > cap ||
        n < SMP_PLTE_AT + 8 + 48 + 4 || src[24] != 4 || src[25] != 3)
        return 0;
    for (int i = 0; i < 8; i++)
        if (src[SMP_PLTE_AT + i] != head[i])
            return 0;
    for (unsigned long i = 0; i < n; i++)
        out[i] = src[i];
    unsigned char ground[3], ink[3];
    smp_tile_colors(slot, st, ground, ink);
    smp_tile_palette(ground, ink, out + SMP_PLTE_AT + 8);
    unsigned crc = smp_crc32(out + SMP_PLTE_AT + 4, 4 + 48);
    unsigned char *cp = out + SMP_PLTE_AT + 8 + 48;
    cp[0] = (unsigned char) (crc >> 24);
    cp[1] = (unsigned char) (crc >> 16);
    cp[2] = (unsigned char) (crc >> 8);
    cp[3] = (unsigned char) crc;
    return 1;
}

#endif
