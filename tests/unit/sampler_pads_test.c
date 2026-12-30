/* SPDX-License-Identifier: GPL-3.0-only */
/* The Sampler's pad page, LEDs and tiles (guest/azmod/sampler_pads.h, #included by run.sh
 * through SMPPADS_INC so the suite runs the production text):
 *
 *   page   the pads are the Sampler's only on EP147's own fresh KEY SHIFT (mode 8): never on
 *          SLIP LOOP (mode 7, the same mode-button bit) or another page, never on a stale or
 *          uncommitted mode, and the last answer holds while a mode button is down
 *   leds   a sounding pad lit at full, a loaded pad dim (12/255), an empty pad dark
 *   tiles  EP147's blank pad art: pressed while sounding, at rest otherwise (the fallback)
 *   tile colors  each pad's tile in its LED's hue: brighter than the LED while loaded, full
 *          while sounding, the unlit native tile when empty; no two pads' tiles or LED cells
 *          alike; the label's palette, its CRC, and pad N gets SAMPLE N
 *   banks  the Mod Menu bank rows (bank_avail.h): azstem's mask -> missing banks, a tap or the
 *          knob never selects one, the selection kept when its bank goes missing */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "check.h"
#include SMPPADS_INC
#include BANKAVAIL_INC

static void test_page(void) {
    ut_suite = "sampler page";
    CHECK("fresh KEY SHIFT (mode 8): the Sampler's", smp_page_answer(8 + 1, 0, 0) == 1);
    CHECK("fresh SLIP LOOP (mode 7): not the Sampler's", smp_page_answer(7 + 1, 0, 1) == 0);
    CHECK("fresh HOT CUE (mode 1): not the Sampler's", smp_page_answer(1 + 1, 0, 1) == 0);
    CHECK("fresh BEAT JUMP 2 (mode 6): not the Sampler's", smp_page_answer(6 + 1, 0, 1) == 0);
    CHECK("fresh mode 0 (blank): not the Sampler's", smp_page_answer(0 + 1, 0, 1) == 0);
    CHECK("a mode button held on KEY SHIFT: still the Sampler's", smp_page_answer(0, 1, 1) == 1);
    CHECK("a mode button held elsewhere: still not", smp_page_answer(0, 1, 0) == 0);
    CHECK("released, not committed yet: native", smp_page_answer(0, 0, 1) == 0);
    CHECK("stale (off the deck screen): native, whatever came before", smp_page_answer(-1, 0, 1) == 0);
    CHECK("stale with a button down: native", smp_page_answer(-1, 1, 1) == 0);
}

/* erp_side's keep-back, one frame at a time: what EP147 is shown of the pad bits */
static unsigned shown(unsigned *held, unsigned padbits, int page) {
    *held = smp_pads_held(*held, padbits, page);
    return page ? 0u : padbits & ~*held;
}
static void test_held(void) {
    ut_suite = "sampler held pads";
    unsigned h = 0;
    CHECK("on the page: nothing reaches EP147", shown(&h, 0x01u, 1) == 0);
    CHECK("the page left with pad 1 still down: still kept", shown(&h, 0x01u, 0) == 0);
    CHECK("another pad pressed meanwhile: native", shown(&h, 0x03u, 0) == 0x02u);
    CHECK("pad 1 let go: nothing kept", shown(&h, 0x02u, 0) == 0x02u && h == 0);
    CHECK("pad 1 pressed again: native", shown(&h, 0x01u, 0) == 0x01u);
    h = 0;
    CHECK("a pad held into the page: released for EP147", shown(&h, 0x04u, 0) == 0x04u &&
                                                              shown(&h, 0x04u, 1) == 0);
    h = 0;
    CHECK("never on the page: nothing kept", shown(&h, 0xFFu, 0) == 0xFFu && h == 0);
}

static void test_leds(void) {
    ut_suite = "sampler leds";
    unsigned char pb[32];
    memset(pb, 0x77, sizeof pb);
    /* pads 1 and 3 loaded, pad 1 sounding; pad 2 "sounding" with no sample cannot be lit */
    smp_led_pads(pb, 0x05u | (0x03u << 8));
    CHECK("sounding pad 1: its hue at full", pb[0] == 0xFF && pb[1] == 0x00 && pb[2] == 0x00);
    CHECK("loaded pad 3: its hue dim (12/255)",
          pb[8] == 0 && pb[9] == (0xFF * 12 + 127) / 255 && pb[10] == 0);
    CHECK("empty pad 2: dark", pb[4] == 0 && pb[5] == 0 && pb[6] == 0);
    int dark = 1;
    for (int i = 3; i < 8; i++)
        dark &= pb[i * 4] == 0 && pb[i * 4 + 1] == 0 && pb[i * 4 + 2] == 0;
    CHECK("empty pads 4-8: dark", dark);
    CHECK("the fourth byte of each cell is left alone", pb[3] == 0x77 && pb[31] == 0x77);
    int distinct = 1;
    for (int i = 0; i < 8; i++)
        for (int j = i + 1; j < 8; j++)
            if (!memcmp(SMP_PAD_RGB[i], SMP_PAD_RGB[j], 3))
                distinct = 0;
    CHECK("eight different pad hues", distinct);
    smp_led_pads(pb, 0xFFu);
    int dim = 1;
    for (int i = 0; i < 8; i++)
        for (int c = 0; c < 3; c++)
            dim &= pb[i * 4 + c] < 0x20;
    CHECK("all loaded, none sounding: all dim", dim);
}

static void test_tiles(void) {
    ut_suite = "sampler tiles";
    CHECK("a sounding pad: the blank pad pressed (16)", smp_tile_index(0, 0x01u | 0x100u) == 16);
    CHECK("a loaded pad at rest: the blank pad (17)", smp_tile_index(0, 0x01u) == 17);
    CHECK("an empty pad: the blank pad (17)", smp_tile_index(4, 0x01u) == 17);
    CHECK("never a key-shift label (0..15)", smp_tile_index(7, 0xFFFFu) >= 16);
    CHECK("an unknown slot: no index", smp_tile_index(8, 0xFFFFu) == -1 && smp_tile_index(-1, 0) == -1);
    CHECK("both indices inside the 18-image art", SMP_TILE_BLANK < SMP_TILE_ART_COUNT);
}


/* the sRGB transfer function, computed here independently of the table */
static int srgb_of(int v) {
    double x = v / 255.0, y = x <= 0.0031308 ? x * 12.92 : 1.055 * pow(x, 1 / 2.4) - 0.055;
    return (int) lround(y * 255.0);
}
static void test_tile_colors(void) {
    ut_suite = "sampler tile colors";
    int table = 1;
    for (int v = 0; v < 256; v++)
        table &= SMP_LIN2SRGB[v] == srgb_of(v);
    CHECK("linear -> sRGB table = the sRGB transfer function", table);
    /* for every pad and every state word: the tile's state is the LED's, and its ground is
     * the pad's hue at the level of that state */
    int hue = 1, states_ok = 1, n = 0;
    for (unsigned state = 0; state < 0x10000u; state += 7u) {
        unsigned char pb[32];
        smp_led_pads(pb, state);
        for (int p = 0; p < 8; p++) {
            const unsigned char *led = pb + p * 4;
            int st = smp_tile_state(p, state), dark = !(led[0] | led[1] | led[2]);
            int loaded = (state >> p) & 1u, sounding = (state >> (8 + p)) & 1u;
            states_ok &= st == (!loaded ? SMP_TILE_EMPTY : sounding ? SMP_TILE_SOUNDING
                                                                    : SMP_TILE_LOADED);
            states_ok &= dark == !loaded;
            unsigned char g[3], ink[3];
            smp_tile_colors(p, st, g, ink);
            for (int c = 0; c < 3; c++) {
                int v = SMP_PAD_RGB[p][c];
                int white = p == 7 && sounding; /* a cool white on the screen */
                static const int cool[3] = {232, 243, 255};
                hue &= g[c] == (dark       ? SMP_TILE_GROUND
                                : white    ? cool[c]
                                : sounding ? srgb_of(v)
                                           : srgb_of((v * SMP_TILE_DIM + 127) / 255));
            }
            n++;
        }
    }
    CHECK("tile state = the LED's: empty (dark) / loaded / sounding", states_ok);
    CHECK("tile ground = the pad's hue at the state's level, for every pad and state",
          hue && n > 70000);
    unsigned char g[3], ink[3];
    smp_tile_colors(0, SMP_TILE_LOADED, g, ink);
    CHECK("pad 1 loaded: red at 40/255 -> ground (110,0,0), white label",
          g[0] == srgb_of(40) && g[1] == 0 && g[2] == 0 && ink[0] == 255 && ink[1] == 255);
    smp_tile_colors(0, SMP_TILE_SOUNDING, g, ink);
    CHECK("pad 1 sounding: LED ff0000 -> ground (255,0,0)", g[0] == 255 && g[1] == 0 && g[2] == 0);
    int dark_ink = 1;
    static const int bright[] = {1, 2, 3, 7}; /* yellow, green, cyan, white */
    for (int k = 0; k < 4; k++) {
        smp_tile_colors(bright[k], SMP_TILE_SOUNDING, g, ink);
        dark_ink &= ink[0] == SMP_TILE_GROUND;
    }
    CHECK("sounding yellow, green, cyan and white: a dark label reads better", dark_ink);
    int colored = 1;
    for (int p = 0; p < 8; p++) {
        smp_tile_colors(p, SMP_TILE_SOUNDING, g, ink);
        int hi = g[0] > g[1] ? g[0] : g[1], lo = g[0] < g[1] ? g[0] : g[1];
        hi = g[2] > hi ? g[2] : hi;
        lo = g[2] < lo ? g[2] : lo;
        colored &= hi - lo > 12;
    }
    CHECK("no sounding ground is one the Day theme takes for gray", colored);
    smp_tile_colors(4, SMP_TILE_SOUNDING, g, ink);
    CHECK("pad 5 sounding (blue): a white label", ink[0] == 255);
    smp_tile_colors(4, SMP_TILE_EMPTY, g, ink);
    CHECK("an empty pad: the unlit native tile, its label at half strength",
          g[0] == 35 && g[1] == 35 && g[2] == 35 && ink[0] == 145 && ink[1] == 145 && ink[2] == 145);
}

/* CIE L*a*b* of an sRGB pixel (D65) */
static void lab_of(const unsigned char c[3], double lab[3]) {
    double l[3];
    for (int i = 0; i < 3; i++) {
        double u = c[i] / 255.0;
        l[i] = u <= 0.04045 ? u / 12.92 : pow((u + 0.055) / 1.055, 2.4);
    }
    double x = (0.4124 * l[0] + 0.3576 * l[1] + 0.1805 * l[2]) / 0.95047;
    double y = 0.2126 * l[0] + 0.7152 * l[1] + 0.0722 * l[2];
    double z = (0.0193 * l[0] + 0.1192 * l[1] + 0.9505 * l[2]) / 1.08883;
    double f[3] = {x, y, z};
    for (int i = 0; i < 3; i++)
        f[i] = f[i] > 0.008856 ? cbrt(f[i]) : 7.787 * f[i] + 16.0 / 116;
    lab[0] = 116 * f[1] - 16;
    lab[1] = 500 * (f[0] - f[1]);
    lab[2] = 200 * (f[1] - f[2]);
}
/* CIE76 color difference of two pads' tiles in state `st` */
static double tile_distance(int p, int q, int st) {
    unsigned char a[3], b[3], ink[3];
    double la[3], lb[3];
    smp_tile_colors(p, st, a, ink);
    smp_tile_colors(q, st, b, ink);
    lab_of(a, la);
    lab_of(b, lb);
    return sqrt(pow(la[0] - lb[0], 2) + pow(la[1] - lb[1], 2) + pow(la[2] - lb[2], 2));
}
static void test_apart(void) {
    ut_suite = "sampler colors apart";
    int loaded = 1, sounding = 1, empty = 1, leds = 1;
    unsigned char pb[32];
    smp_led_pads(pb, 0xFFu);
    for (int p = 0; p < 8; p++) {
        unsigned char a[3], e[3], ink[3];
        double la[3], le[3];
        smp_tile_colors(p, SMP_TILE_LOADED, a, ink);
        smp_tile_colors(p, SMP_TILE_EMPTY, e, ink);
        lab_of(a, la);
        lab_of(e, le);
        empty &= sqrt(pow(la[0] - le[0], 2) + pow(la[1] - le[1], 2) + pow(la[2] - le[2], 2)) > 20.0;
        for (int q = p + 1; q < 8; q++) {
            loaded &= tile_distance(p, q, SMP_TILE_LOADED) > 20.0;
            sounding &= tile_distance(p, q, SMP_TILE_SOUNDING) > 20.0;
            int most = 0;
            for (int c = 0; c < 3; c++) {
                int d = abs(pb[p * 4 + c] - pb[q * 4 + c]);
                most = d > most ? d : most;
            }
            leds &= most >= 3;
        }
    }
    CHECK("no two loaded tiles closer than CIE76 20", loaded);
    CHECK("no two sounding tiles closer than CIE76 20", sounding);
    CHECK("a loaded tile is never near the empty one", empty);
    CHECK("no two loaded LED cells within 2 in every channel", leds);
}

/* an independent CRC-32 (table driven) */
static unsigned ref_crc(const unsigned char *p, unsigned long n) {
    unsigned t[256];
    for (unsigned i = 0; i < 256; i++) {
        unsigned c = i;
        for (int k = 0; k < 8; k++)
            c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        t[i] = c;
    }
    unsigned c = 0xFFFFFFFFu;
    while (n--)
        c = t[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}
static unsigned be32(const unsigned char *p) {
    return (unsigned) p[0] << 24 | (unsigned) p[1] << 16 | (unsigned) p[2] << 8 | p[3];
}
static void test_tile_png(void) {
    ut_suite = "sampler tile labels";
    static const unsigned char *const lab[8] = {SMP_LABEL_1, SMP_LABEL_2, SMP_LABEL_3, SMP_LABEL_4,
                                                SMP_LABEL_5, SMP_LABEL_6, SMP_LABEL_7, SMP_LABEL_8};
    static const unsigned long len[8] = {sizeof SMP_LABEL_1, sizeof SMP_LABEL_2, sizeof SMP_LABEL_3,
                                         sizeof SMP_LABEL_4, sizeof SMP_LABEL_5, sizeof SMP_LABEL_6,
                                         sizeof SMP_LABEL_7, sizeof SMP_LABEL_8};
    unsigned char ground[3] = {35, 35, 35}, white[3] = {255, 255, 255}, pal[48];
    smp_tile_palette(ground, white, pal);
    int native = 1;
    for (int k = 0; k < 16; k++)
        native &= pal[k * 3] == 35 + SMP_INK_LEVEL[k] && pal[k * 3 + 2] == 35 + SMP_INK_LEVEL[k];
    CHECK("gray 35 / white: the 16 native ink levels exactly", native);
    int asis = 1;
    for (int p = 0; p < 8; p++)
        asis &= !memcmp(lab[p] + SMP_PLTE_AT + 8, pal, 48);
    CHECK("the shipped labels carry that palette (the native look)", asis);
    int diff = 1;
    for (int p = 0; p < 8; p++)
        for (int q = p + 1; q < 8; q++)
            diff &= len[p] != len[q] || memcmp(lab[p], lab[q], len[p]) != 0;
    CHECK("eight different labels", diff);
    unsigned char out[600];
    int ok = 1, crc_ok = 1, rest = 1, colors = 1;
    for (int p = 0; p < 8; p++)
        for (int st = 0; st < SMP_TILE_STATES; st++) {
            ok &= smp_tile_png(lab[p], len[p], p, st, out, sizeof out);
            unsigned char g[3], ink[3], want[48];
            smp_tile_colors(p, st, g, ink);
            smp_tile_palette(g, ink, want);
            colors &= !memcmp(out + SMP_PLTE_AT + 8, want, 48) && !memcmp(out + SMP_PLTE_AT + 8, g, 3);
            crc_ok &= be32(out + SMP_PLTE_AT + 8 + 48) == ref_crc(out + SMP_PLTE_AT + 4, 52);
            rest &= !memcmp(out, lab[p], SMP_PLTE_AT + 8) &&
                    !memcmp(out + SMP_PLTE_AT + 60, lab[p] + SMP_PLTE_AT + 60, len[p] - SMP_PLTE_AT - 60);
        }
    CHECK("every pad and state: a label made", ok);
    CHECK("its palette = the pad's colors in that state (level 0 = the ground)", colors);
    CHECK("its PLTE CRC is right", crc_ok);
    CHECK("everything but the palette is the label's own bytes", rest);
    smp_tile_png(lab[1], len[1], 1, SMP_TILE_SOUNDING, out, sizeof out);
    CHECK("pad 2 sounding: ground = the pad's full hue on the screen",
          out[SMP_PLTE_AT + 8] == SMP_LIN2SRGB[0xD0] && out[SMP_PLTE_AT + 9] == 255 &&
              out[SMP_PLTE_AT + 10] == 0);
    unsigned char bad[600];
    memcpy(bad, lab[0], len[0]);
    bad[SMP_PLTE_AT + 4] = 'X';
    CHECK("a label without its PLTE where expected: refused", !smp_tile_png(bad, len[0], 0, 0, out, sizeof out));
    CHECK("too small a buffer: refused", !smp_tile_png(lab[0], len[0], 0, 0, out, 64));
    CHECK("an unknown pad or state: refused",
          !smp_tile_png(lab[0], len[0], 8, 0, out, sizeof out) &&
              !smp_tile_png(lab[0], len[0], 0, 3, out, sizeof out));
    for (int p = 0; p < 8; p++) {
        unsigned long n = 0;
        const unsigned char *l = smp_label(p, &n);
        char what[64];
        snprintf(what, sizeof what, "pad %d shows SAMPLE %d", p + 1, p + 1);
        CHECK(what, l == lab[p] && n == len[p]);
    }
    unsigned long n = 1;
    CHECK("no label for an unknown pad", smp_label(8, &n) == NULL && n == 0);
}

static void test_banks(void) {
    ut_suite = "sampler banks";
    CHECK("azstem has not answered: no bank missing", bank_missing_mask(0, 0u, 4) == 0u);
    CHECK("Banks 1 and 3 on the stick: 2 and 4 missing", bank_missing_mask(1, 0x5u, 4) == 0xAu);
    CHECK("no SAMPLER folder: all four missing", bank_missing_mask(1, 0u, 4) == 0xFu);
    CHECK("bits past the row ignored", bank_missing_mask(1, 0xF1u, 4) == 0xEu);
    unsigned miss = 0xAu; /* Banks 2 and 4 missing */
    CHECK("a tap on a bank on the stick selects it", bank_tap(miss, 0, 2) == 2);
    CHECK("a tap on a missing bank changes nothing", bank_tap(miss, 0, 1) == 0 && bank_tap(miss, 2, 3) == 2);
    CHECK("the knob skips missing banks: 1 -> 3", bank_step(miss, 4, 0) == 2);
    CHECK("...and wraps: 3 -> 1", bank_step(miss, 4, 2) == 0);
    CHECK("the selected bank gone missing stays selected (no step by itself)",
          bank_is_missing(0x1u, 0) && bank_tap(0x1u, 0, 0) == 0);
    CHECK("...the knob moves on from it to a bank on the stick", bank_step(0x1u, 4, 0) == 1);
    CHECK("every other bank missing: the knob stays", bank_step(0xEu, 4, 0) == 0);
    CHECK("all missing: nothing selectable", bank_step(0xFu, 4, 1) == 1 && bank_tap(0xFu, 1, 3) == 1);
    CHECK("nothing missing: plain cycle 4 -> 1", bank_step(0u, 4, 3) == 0);
    CHECK("a stick swap: the new mask grays the new set",
          bank_missing_mask(1, 0x4u, 4) == 0xBu && bank_missing_mask(1, 0x3u, 4) == 0xCu);
}

int main(void) {
    test_page();
    test_held();
    test_leds();
    test_tiles();
    test_tile_colors();
    test_apart();
    test_tile_png();
    test_banks();
    return ut_summary();
}
