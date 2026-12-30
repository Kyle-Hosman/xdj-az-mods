/* SPDX-License-Identifier: GPL-3.0-only */
/* sampler_pads.c: the Sampler on the deck side. Included from azmod.c after
 * drum_roll_display.c.
 *
 * With the Sampler on, the KEY SHIFT pad page (EP147 pad mode 8) plays eight samples per deck:
 *   - input: on that page every pad press starts its pad's sample (azstem_sampler_pad) and
 *     never reaches EP147, so the key never changes (erp_pads_sampler, from erp_side);
 *   - LEDs: a pad with a sample is its hue dimmed, a sounding pad full, an empty pad dark
 *     (sampler_leds, from the LED ioctl);
 *   - tiles: SAMPLE 1 .. SAMPLE 8 in each pad's LED color instead of the key-shift labels
 *     (sampler_tiles_enforce, from the waveform paint);
 *   - caption: the native SAMPLER strip in the KEY SHIFT caption slot (sampler_caption_tick,
 *     from the repaint timer).
 * Off, none of these writes anything: the KEY SHIFT page is EP147's own.
 *
 * Its gate is its own (sampler_page: the Sampler on and EP147's fresh pad mode KEY SHIFT). It
 * shares no state with Drum Roll: not its SLIP LOOP gate, latch, caption pointer (Drum Roll
 * swaps entry 3 word 1, the Sampler word 0), LED block or tile indices. The deck is the logical
 * deck the pad side drives, by identity; an unknown deck gets nothing. */
#include "sampler_pads.h"

/* azstem's Sampler exports, resolved on first use (azstem.so may load after us; a missing
 * symbol means no Sampler audio, never a crash). The pad and state functions are read by the
 * bus threads. */
static void (*g_smp_bank_fn)(int);
static int (*g_smp_avail_fn)(void);
static void (*g_smp_vol_fn)(int);
static void (*g_smp_pad_fn)(int, int);
static unsigned (*g_smp_state_fn)(int);
static _Atomic int g_smp_page_last[AZMOD_PAD_DECKS]; /* sampler_page's last answer, per side */

/* Is side d (driving logical deck ld) on the Sampler's page right now? Bus threads. */
static int sampler_page(int d, int ld) {
    if (!__atomic_load_n(&g_smp_arm, __ATOMIC_ACQUIRE))
        return 0;
    if (d < 0 || d >= AZMOD_PAD_DECKS || ld < 0 || ld >= AZMOD_STEM_DECKS)
        return 0; /* unknown deck: not ours */
    int r = smp_page_answer(pad_mode_fresh(d, ld), __atomic_load_n(&g_mode_down[d], __ATOMIC_RELAXED),
                            __atomic_load_n(&g_smp_page_last[d], __ATOMIC_RELAXED));
    __atomic_store_n(&g_smp_page_last[d], r, __ATOMIC_RELAXED);
    return r;
}

/* The pads of one ErP frame side while it is the Sampler's page: each new press starts its
 * pad's sample on deck ld, and every pad bit is cleared (level, as long as a pad is held) so
 * EP147's key shift never acts. */
static void erp_pads_sampler(uint8_t *eb, int ld, int off, unsigned padbits, unsigned rise8,
                             int crc_in) {
    void (*pad)(int, int) = __atomic_load_n(&g_smp_pad_fn, __ATOMIC_ACQUIRE);
    if (pad && rise8)
        for (int i = 0; i < 8; i++)
            if (rise8 & (1u << i))
                pad(ld, i);
    if ((padbits & 0xFFu) && crc_in) {
        eb[off] = 0;
        frame_crc_stamp(eb, 28);
    }
}

/* The eight pad cells of one side's LED block while it is the Sampler's page. LED ioctl. */
static void sampler_leds(unsigned char *pb, int ld) {
    unsigned (*st)(int) = __atomic_load_n(&g_smp_state_fn, __ATOMIC_ACQUIRE);
    smp_led_pads(pb, st ? st(ld) : 0u);
}

/* Publish the Mod Menu's Sampler settings to the bus threads and azstem. Overlay thread. */
static void ov_sync_sampler(void) {
    if (!__atomic_load_n(&g_smp_pad_fn, __ATOMIC_ACQUIRE)) {
        *(void **) &g_smp_bank_fn = dlsym(RTLD_DEFAULT, "azstem_sampler_bank");
        *(void **) &g_smp_avail_fn = dlsym(RTLD_DEFAULT, "azstem_sampler_available");
        *(void **) &g_smp_vol_fn = dlsym(RTLD_DEFAULT, "azstem_sampler_volume");
        __atomic_store_n((void **) &g_smp_state_fn, dlsym(RTLD_DEFAULT, "azstem_sampler_state"),
                         __ATOMIC_RELEASE);
        __atomic_store_n((void **) &g_smp_pad_fn, dlsym(RTLD_DEFAULT, "azstem_sampler_pad"),
                         __ATOMIC_RELEASE);
    }
    int on = az_on(AZF_SAMPLER) ? 1 : 0;
    if (__atomic_exchange_n(&g_smp_arm, on, __ATOMIC_ACQ_REL) != on)
        dbg("sampler: %s\n", on ? "ON" : "off");
    /* the bank is loaded only while the Sampler is on (0 = off: azstem frees the samples and
     * keeps the stick's files closed). Sent once azstem's export is there. */
    static int last_bank = -1;
    int want = on ? az_get(AZF_SAMPLER_BANK) + 1 : 0;
    if (want != last_bank && g_smp_bank_fn) {
        last_bank = want;
        g_smp_bank_fn(want);
        dbg("sampler: bank %d\n", want);
    }
    /* 5 % steps from 0, as the row lists them. An azstem without the export plays at 100 %. */
    static int last_vol = -1;
    int vol = 5 * az_get(AZF_SAMPLER_VOLUME);
    if (vol != last_vol && g_smp_vol_fn) {
        last_vol = vol;
        g_smp_vol_fn(vol);
        dbg("sampler: volume %d%%\n", vol);
    }
    int avail = g_smp_avail_fn ? g_smp_avail_fn() : 0;
    g_state.sampler_no_samples = g_smp_avail_fn ? (avail == 0) : false;
    g_state.sampler_banks_missing =
        bank_missing_mask(g_smp_avail_fn != NULL, (unsigned) avail, az_n_choices(AZF_SAMPLER_BANK));
}

/* ---- caption: the SAMPLER strip in the KEY SHIFT slot ----
 * EP147's pad-title writer loads the KEY SHIFT caption from PAD_TITLE_TBL entry 3 word 0 (and
 * SLIP LOOP's from word 1, which Drum Roll owns). Nothing else in EP147 reads or writes word 0.
 * The table is process-wide, so every deck on KEY SHIFT shows the same caption: right for a
 * mod that is on or off for all decks. The writer keeps its decoded strip until the grid's mode
 * changes, so a switch re-runs it for every grid on KEY SHIFT with its stored mode (+0xe8)
 * poisoned. Message thread (the repaint timer), where the writer itself runs. */
#define SMP_TITLE_W0 (EP_3b35f40 + 3 * 16) /* PAD_TITLE_TBL entry 3 word 0 */
#define CAPTION_KEYSHIFT_READ 0x2c1        /* bytes EP147 reads from word 0 */
_Static_assert(sizeof g_caption_sampler_png >= CAPTION_KEYSHIFT_READ,
               "EP147 reads 0x2c1 bytes from the KEY SHIFT caption pointer");
static uintptr_t g_smp_cap_stock; /* word 0 as EP147 set it */
static int g_smp_cap_applied = -1;
static void sampler_caption_tick(void) {
    if (!EP_3b35f40)
        return; /* unknown build */
    int want = __atomic_load_n(&g_smp_arm, __ATOMIC_ACQUIRE);
    if (want == g_smp_cap_applied)
        return;
    uintptr_t *w0 = (uintptr_t *) SMP_TITLE_W0;
    uintptr_t ours = (uintptr_t) g_caption_sampler_png, cur = *w0;
    if (cur != ours)
        g_smp_cap_stock = cur;
    g_smp_cap_applied = want;
    if (!want && cur != ours)
        return; /* off and never applied: the slot is EP147's, untouched */
    if (want)
        *w0 = ours;
    else if (g_smp_cap_stock)
        *w0 = g_smp_cap_stock;
    for (int d = 0; d < AZMOD_STEM_DECKS; d++) {
        long g = (long) wref_get(WSLOT(&g_title_grid[d]));
        if (!g_orig_titleupd || !g_orig_modeget || !title_grid_alive(g))
            continue;
        if (g_orig_modeget(*(long *) (g + 0xc8)) != SMP_KEYSHIFT_MODE)
            continue; /* another page: it decodes the KEY SHIFT strip when it gets there */
        __atomic_store_n((int *) (g + 0xe8), -1, __ATOMIC_RELAXED);
        g_orig_titleupd(g);
    }
}

/* ---- tiles: SAMPLE 1 .. SAMPLE 8 on the KEY SHIFT page, in each pad's LED color ----
 * The KEY SHIFT child of each pad tile (PadKeyShiftWidget, tile +0xf8) shows art index
 * [[child+0xf0]+0xc8] from its 18-entry ImagesComponent; EP147's refresh writes 2*pad / 2*pad+1
 * there. While the Sampler is on, each tile's array is grown by its pad's three label images
 * (empty, loaded, sounding: smp_tile_png, decoded once) and every paint re-asserts the one
 * the pad's state asks for, as drum_tiles_enforce does for SLIP LOOP. If the images cannot be
 * made, the tile shows EP147's blank pad art instead (smp_tile_index). When the Sampler goes
 * off, each tile gets its resting key-shift art back once (EP147's next refresh then owns it
 * again). Message thread, from the waveform paint. Tiles come from the tile constructor's
 * capture (g_slip_tile, by grid and slot), each proven by vtable before use; a grid whose deck
 * is unknown is left alone. */
#define KEYSHIFT_WIDGET_VT EP_2d86960 /* gui::waveform::PadKeyShiftWidget (RTTI) */
#define KEYSHIFT_CHILD_OFF 0xf8UL
#define SMP_PNG_CAP 512 /* the largest smptile.h label is well under this (asserted) */
_Static_assert(sizeof SMP_LABEL_1 <= SMP_PNG_CAP && sizeof SMP_LABEL_2 <= SMP_PNG_CAP &&
                   sizeof SMP_LABEL_3 <= SMP_PNG_CAP && sizeof SMP_LABEL_4 <= SMP_PNG_CAP &&
                   sizeof SMP_LABEL_5 <= SMP_PNG_CAP && sizeof SMP_LABEL_6 <= SMP_PNG_CAP &&
                   sizeof SMP_LABEL_7 <= SMP_PNG_CAP && sizeof SMP_LABEL_8 <= SMP_PNG_CAP,
               "a Sampler tile label does not fit its buffer");
static struct fx_img g_smp_art[8][SMP_TILE_STATES];
/* each image's own PNG bytes, kept for the process: the decoder is handed a distinct, lasting
 * buffer per image */
static unsigned char g_smp_png[8][SMP_TILE_STATES][SMP_PNG_CAP];
static int g_smp_art_ok; /* 1 = all 24 decoded; -1 = a label was refused (never retried) */
static int smp_art_ready(void) {
    if (g_smp_art_ok)
        return g_smp_art_ok > 0;
    fx_fns_resolve();
    if (!fx_img_from_mem || !fx_img_assign)
        return 0;
    for (int p = 0; p < 8; p++)
        for (int st = 0; st < SMP_TILE_STATES; st++) {
            if (fx_img_val(&g_smp_art[p][st]))
                continue;
            unsigned long n = 0;
            const unsigned char *src = smp_label(p, &n);
            if (!src || !smp_tile_png(src, n, p, st, g_smp_png[p][st], SMP_PNG_CAP)) {
                g_smp_art_ok = -1;
                dbg("sampler: tile label %d refused\n", p + 1);
                return 0;
            }
            g_smp_art[p][st] = fx_img_from_mem(g_smp_png[p][st], (int) n);
            if (!fx_img_val(&g_smp_art[p][st]))
                return 0; /* decoder not ready: retry on the next paint */
        }
    g_smp_art_ok = 1;
    return 1;
}
/* The index of pad `slot`'s first label image in the KEY SHIFT ImagesComponent `model` (its
 * three follow: empty, loaded, sounding), growing the array once by them; -1 = not possible
 * (the caller shows the blank art). Grown = the array's last three entries are this pad's, so
 * an array EP147 rebuilt is grown again. `model` is vtable-checked by the caller. */
static int smp_tile_grow(uintptr_t model, int slot) {
    if (slot < 0 || slot > 7 || !smp_art_ready())
        return -1;
    uintptr_t *arrp = (uintptr_t *) (model + 0xd0);
    uint32_t *cntp = (uint32_t *) (model + 0xe0);
    uintptr_t arr = *arrp;
    uint32_t cnt = *cntp;
    if (arr <= 0x10000 || (arr & 7) || cnt < SMP_TILE_ART_COUNT || cnt > 256)
        return -1;
    int ours = cnt >= SMP_TILE_ART_COUNT + SMP_TILE_STATES;
    for (int i = 0; i < SMP_TILE_STATES && ours; i++)
        ours = ((const uintptr_t *) arr)[cnt - SMP_TILE_STATES + i] == fx_img_val(&g_smp_art[slot][i]);
    if (!ours) {
        void *grown = malloc((cnt + SMP_TILE_STATES) * 8);
        if (!grown)
            return -1;
        memcpy(grown, (void *) arr, cnt * 8);
        memset((char *) grown + cnt * 8, 0, SMP_TILE_STATES * 8);
        for (int i = 0; i < SMP_TILE_STATES; i++)
            fx_img_assign((char *) grown + (cnt + i) * 8, &g_smp_art[slot][i]);
        *(volatile uintptr_t *) arrp = (uintptr_t) grown;
        *(volatile uint32_t *) cntp = cnt + SMP_TILE_STATES;
        /* old block leaked on purpose: a paint may still read it this frame */
        cnt += SMP_TILE_STATES;
    }
    return (int) cnt - SMP_TILE_STATES;
}
static int g_smp_tiles_applied;
static void sampler_tiles_enforce(void) {
    int on = __atomic_load_n(&g_smp_arm, __ATOMIC_ACQUIRE);
    if (!on && !g_smp_tiles_applied)
        return;
    if (!KEYSHIFT_WIDGET_VT)
        return; /* unknown build */
    unsigned (*st)(int) = __atomic_load_n(&g_smp_state_fn, __ATOMIC_ACQUIRE);
    long tw[AZMOD_STEM_DECKS * 8];
    int tslot[AZMOD_STEM_DECKS * 8], nj = 0;
    unsigned tstate[AZMOD_STEM_DECKS * 8];
    for (int g = 0; g < AZMOD_STEM_DECKS; g++) {
        int gdeck = deck_for_modeobj(__atomic_load_n(&g_padgrid_ds[g], __ATOMIC_RELAXED));
        if (gdeck < 0 || gdeck >= AZMOD_STEM_DECKS)
            continue;
        unsigned state = (on && st) ? st(gdeck) : 0u;
        for (int slot = 0; slot < 8; slot++) {
            long t = (long) wref_get(WSLOT(&g_slip_tile[g][slot]));
            if (t <= 0x10000)
                continue;
            tw[nj] = t;
            tslot[nj] = slot;
            tstate[nj] = state;
            nj++;
        }
    }
    g_smp_tiles_applied = on;
    if (!nj)
        return;
    uintptr_t ad[2 * AZMOD_STEM_DECKS * 8], v[2 * AZMOD_STEM_DECKS * 8];
    int ok[2 * AZMOD_STEM_DECKS * 8];
    for (int j = 0; j < nj; j++) {
        ad[2 * j] = (uintptr_t) tw[j];
        ad[2 * j + 1] = (uintptr_t) tw[j] + KEYSHIFT_CHILD_OFF;
    }
    own_qv(2 * nj, ad, v, ok); /* each tile's class and its KEY SHIFT child */
    long child[AZMOD_STEM_DECKS * 8];
    for (int j = 0; j < nj; j++)
        child[j] = (ok[2 * j] && (long) v[2 * j] == (long) PADTILE_VT && ok[2 * j + 1])
                       ? (long) v[2 * j + 1]
                       : 0;
    for (int j = 0; j < nj; j++) {
        ad[2 * j] = child[j] > 0x10000 ? (uintptr_t) child[j] : 0;
        ad[2 * j + 1] = child[j] > 0x10000 ? (uintptr_t) child[j] + TILE_MODEL_OFF : 0;
    }
    own_qv(2 * nj, ad, v, ok); /* children of tiles proven above */
    for (int j = 0; j < nj; j++) {
        if (child[j] <= 0x10000 || !ok[2 * j] || v[2 * j] != KEYSHIFT_WIDGET_VT || !ok[2 * j + 1])
            continue;
        uintptr_t model = v[2 * j + 1];
        if (model <= 0x10000 || (model & 7) || *(uintptr_t *) model != IMAGESCOMP_VT ||
            *(uint32_t *) (model + 0xe0) < SMP_TILE_ART_COUNT)
            continue; /* not the 18-image KEY SHIFT art: leave it */
        int want = 2 * tslot[j] + 1; /* off: the resting key-shift art */
        if (on) {
            int base = smp_tile_grow(model, tslot[j]);
            want = base >= 0 ? base + smp_tile_state(tslot[j], tstate[j])
                             : smp_tile_index(tslot[j], tstate[j]);
        }
        if (want < 0)
            continue;
        int *idx = (int *) (model + MODEL_IDX_OFF);
        if (*idx == want)
            continue;
        *idx = want;
        ((void (*)(long)) PAD_REPAINT)(tw[j]);
    }
}
