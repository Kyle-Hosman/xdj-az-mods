/* SPDX-License-Identifier: GPL-3.0-only */
/* The Mod Menu's slider row (Sampler > Volume, 0 .. 200 % in steps of 5):
 *   - the row: a track under the label and the value, a touch target at least 48 px high;
 *   - touch: a press jumps there, a drag follows the finger (off the row too), never scrolls the
 *     pane, and the value is saved once, at the lift;
 *   - knob: a press takes hold, a detent is 5 %, both ends stop, a press or BACK lets go;
 *   - the compact list: a tap along the track, and the knob.
 * menu.c is #included (MENU_C) for its statics; stand-ins as menutall_test.c. */
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "check.h"
#include MENU_C

/* ---- text: what was drawn, where and at what size ---------------------------------------- */
static struct {
    int x, y, w, h, px;
    char s[64];
} g_txt[512];
static int g_ntxt;
int azmod_ttf_menu(const azmod_fb *fb, int x, int y, int w, int h, const char *s, int px, int track, int bold, uint32_t c) {
    (void) fb;
    (void) track;
    (void) bold;
    (void) c;
    if (g_ntxt < 512) {
        g_txt[g_ntxt].x = x;
        g_txt[g_ntxt].y = y;
        g_txt[g_ntxt].w = w;
        g_txt[g_ntxt].h = h;
        g_txt[g_ntxt].px = px;
        snprintf(g_txt[g_ntxt].s, 64, "%s", s);
        g_ntxt++;
    }
    return 1;
}
int azmod_ttf_menu2(const azmod_fb *fb, int x, int y, int w, int h, const char *s, int px, int track, int bold,
                    uint32_t c, int split, uint32_t c2) {
    (void) split;
    (void) c2;
    return azmod_ttf_menu(fb, x, y, w, h, s, px, track, bold, c);
}
int azmod_dm_on(void) { return 0; }
uint32_t azmod_dm_map(uint32_t c) { return c; }
int azmod_dm_key(void) { return 0; }
int azcm_count(void) { return 0; }
int azcm_info(int i, azcm_info_t *out) {
    (void) i;
    (void) out;
    return -1;
}
void azcm_screen_draw(int i, az_draw *d, az_rect area) {
    (void) i;
    (void) d;
    (void) area;
}
int azcm_screen_input(int i, const az_event *ev) {
    (void) i;
    (void) ev;
    return 0;
}
void azcm_screen_enter(int i) { (void) i; }

#define W 1280
#define H 800
static uint8_t g_px[W * H * 4];
static azmod_fb g_fb = {g_px, W, H, W * 4};
static uint32_t px_at(int x, int y) { return *(uint32_t *) (g_px + (size_t) y * W * 4 + (size_t) x * 4) & 0xffffffu; }
static void draw(azmod_state *s) {
    memset(g_px, 0, sizeof g_px);
    g_ntxt = 0;
    azmod_composite(s, &g_fb);
}
static long g_t = 1000;
static long glide_clock(void) { return g_mnow; }
static void glide_settle(azmod_state *s) {
    for (int k = 0; k < 600 && (g_lgl.on || g_rgl.on); k++) {
        azmod_menu_clock(g_mnow + 16);
        azmod_tick(s);
    }
    if (g_t < g_mnow) g_t = g_mnow;
}
static void knob(azmod_state *s, int d, bool click) {
    azmod_input(s, &g_fb, 0, 0, false, d, click);
    glide_settle(s);
}
/* a tap as the deck sends it: press, then release at the same point */
static void tap(azmod_state *s, int x, int y) {
    g_t += 1000;
    azmod_menu_clock(g_t);
    azmod_input(s, &g_fb, x, y, true, 0, false);
    azmod_menu_clock(g_t + 60);
    azmod_pane_drag(s, &g_fb, x, y, 2);
}
static int saves; /* what azmod.c's handle_action would write */
static void took(const azmod_state *s) { saves += s->config_dirty ? 1 : 0; }
static int drag_to(azmod_state *s, int x, int y, int phase) {
    s->config_dirty = false;
    g_t += 16;
    azmod_menu_clock(g_t);
    int r = azmod_pane_drag(s, &g_fb, x, y, phase);
    if (r == 2)
        took(s); /* the overlay acts only on 2 */
    return r;
}
static void press(azmod_state *s, int x, int y) {
    g_t += 1000;
    azmod_menu_clock(g_t);
    azmod_input(s, &g_fb, x, y, true, 0, false);
    took(s);
}
static void turn(azmod_state *s, int d, bool click) {
    knob(s, d, click);
    took(s);
}
static int vol(void) { return az_get(AZF_SAMPLER_VOLUME); }

int main(void) {
    ut_suite = "menu slider";
    az_defaults();
    azmod_state s;
    azmod_state_init(&s);
    azmod_set_docked(true);
    s.menu_focused = 1;
    g_glide_ms = glide_clock;
    az_set(AZF_SAMPLER, 1);
    azmod_menu_reset(&s);
    c_select(&s, AZF_SAMPLER);
    draw(&s);

    CHECK("41 values, 0 %% to 200 %%, 100 %% by default",
          az_n_choices(AZF_SAMPLER_VOLUME) == 41 && vol() == 20 &&
              !strcmp(az_choice_label(AZF_SAMPLER_VOLUME, 0), "0%") &&
              !strcmp(az_choice_label(AZF_SAMPLER_VOLUME, 40), "200%"));
    az_toggle(AZF_SAMPLER_VOLUME);
    CHECK("a toggle has no meaning for it", vol() == 20);

    int r[AZI_COUNT], m = c_detail(AZF_SAMPLER, r), k = -1;
    for (int j = 0; j < m; j++)
        if (r[j] == AZF_SAMPLER_VOLUME)
            k = j;
    CHECK("the Sampler's pane has the row", k > 0);
    int x0, cy, tw, rx, ry, rw, rh;
    c_slider_track(&g_fb, AZF_SAMPLER, k, AZF_SAMPLER_VOLUME, &x0, &cy, &tw);
    c_detail_rect(&g_fb, AZF_SAMPLER, k, &rx, &ry, &rw, &rh);
    CHECK("the track is inside its row", x0 > rx && x0 + tw < rx + rw && cy > ry && cy < ry + rh);
    int hit = 0;
    for (int y = ry; y < ry + rh + 40; y++)
        hit += c_ctl_at(&s, &g_fb, x0 + tw / 2, y) == ((k << 8) | C_SLIDER_PART);
    CHECK("its touch target is at least 48 px high", hit >= 48);

    /* a tap */
    saves = 0;
    press(&s, x0 + tw * 3 / 4, cy);
    CHECK("a press jumps there, heard at once, not yet saved", vol() == 30 && saves == 0);
    drag_to(&s, x0 + tw * 3 / 4, cy, 2);
    CHECK("the lift saves it, once", vol() == 30 && saves == 1 && !s.slider_held);
    /* a drag */
    saves = 0;
    int scroll = g_rscroll;
    press(&s, x0, cy);
    CHECK("the left end is 0 %%", vol() == 0);
    drag_to(&s, x0 + tw / 4, cy - 200, 1);
    CHECK("the value follows the finger off the row", vol() == 10 && saves == 0);
    drag_to(&s, x0 + tw + 500, cy + 400, 1);
    CHECK("past the right end it stays at 200 %%", vol() == 40 && saves == 0);
    drag_to(&s, x0 - 900, cy, 1);
    CHECK("past the left end at 0 %%", vol() == 0);
    drag_to(&s, x0 + tw / 2, 10, 2);
    CHECK("one save, at the lift, and the pane did not scroll",
          vol() == 20 && saves == 1 && g_rscroll == scroll);
    saves = 0;
    press(&s, x0 + tw / 2, cy);
    drag_to(&s, x0 + tw / 2, cy, 2);
    CHECK("a tap that changes nothing saves nothing", saves == 0);

    /* the knob: the focus is on the row after the touch */
    CHECK("the touch left the knob on the row", s.pane == 1 && s.menu_sel == AZF_SAMPLER_VOLUME);
    saves = 0;
    turn(&s, 0, true);
    CHECK("a knob press takes hold", s.slider_held == AZF_SAMPLER_VOLUME + 1 && saves == 0);
    turn(&s, 1, false);
    CHECK("one detent is 5 %%", vol() == 21);
    turn(&s, -3, false);
    CHECK("several detents, several steps", vol() == 18);
    turn(&s, 60, false);
    CHECK("stops at 200 %%", vol() == 40);
    turn(&s, -60, false);
    CHECK("stops at 0 %%, the focus stays", vol() == 0 && s.menu_sel == AZF_SAMPLER_VOLUME && saves == 0);
    turn(&s, 4, false);
    turn(&s, 0, true);
    CHECK("a press lets go and saves once", vol() == 4 && !s.slider_held && saves == 1);
    turn(&s, -1, false);
    CHECK("let go, the knob moves between rows again", vol() == 4 && s.menu_sel != AZF_SAMPLER_VOLUME);
    turn(&s, 1, false);
    saves = 0;
    turn(&s, 0, true);
    turn(&s, 2, false);
    s.config_dirty = false;
    CHECK("BACK lets go of it and stays on the row",
          azmod_back(&s) && !s.slider_held && s.pane == 1 && s.menu_sel == AZF_SAMPLER_VOLUME);
    took(&s);
    CHECK("...saving once", vol() == 6 && saves == 1);
    CHECK("the next BACK leaves the pane", azmod_back(&s) && s.pane == 0);

    /* the Sampler off: grayed and inert */
    az_set(AZF_SAMPLER, 0);
    CHECK("off: no touch target", c_ctl_at(&s, &g_fb, x0 + tw / 2, cy) != ((k << 8) | C_SLIDER_PART));
    az_set(AZF_SAMPLER, 1);

    /* the compact list */
    azmod_set_docked(false);
    az_set(AZF_SAMPLER_VOLUME, 20);
    s.mode = AZ_OPEN;
    s.menu_sel = AZF_SAMPLER_VOLUME;
    c_cshow(&g_fb, AZF_SAMPLER_VOLUME);
    draw(&s);
    item_slider_track(&g_fb, AZF_SAMPLER_VOLUME, &x0, &cy, &tw);
    saves = 0;
    press(&s, x0 + tw / 4, cy);
    CHECK("compact: a tap along the track jumps there and saves", vol() == 10 && saves == 1);
    saves = 0;
    turn(&s, 0, true);
    turn(&s, 2, false);
    turn(&s, 0, true);
    CHECK("compact: the knob holds, turns and lets go", vol() == 12 && saves == 1 && !s.slider_held);
    return ut_summary();
}
