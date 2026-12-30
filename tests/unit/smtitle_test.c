/* SPDX-License-Identifier: GPL-3.0-only */
/* Whether a painting label is a track title of the two-pane track pane (guest/azmod/stem_marks.c
 * sm_title_prep), compiled from the real function over fake components in this process's memory.
 * A registered title under its list's ListBox is one, with or without a mark. A label that only
 * sits at a freed title's address (a playlist row built after the track pane's rows went) is
 * not one: the answer is 0, so the label paint goes on to the playlist rows' code with it.
 * SM_SRC = the extracted function under test. */
#include "check.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SM_TL 64
#define TRACKLIST_WIDGET_VT 0x2b00000ul
#define SMK_W 16
#define SMK_H 29
#define SMK_INSET_TRACK 8

struct sm_w {
    long long ms;
};
struct sm_tprep {
    struct sm_w *e;
    uintptr_t w;
    int row, x0, y0, lw, lh;
};
/* plain fields: one thread here, and the __atomic builtins the function uses take them */
static struct {
    unsigned long comp, w;
    int row;
} g_tl[SM_TL];
static uintptr_t g_tl_live[SM_TL];
static uintptr_t wref_get(uintptr_t *slot) { return *slot; }
static int g_on_msg = 1;
static int on_msg_thread(void) { return g_on_msg; }
/* a fake object is 16 words of this process's memory; anything else does not read */
static uintptr_t g_obj[8][16];
static int own_q(uintptr_t a, uintptr_t *out) {
    if (a < (uintptr_t) g_obj || a + sizeof *out > (uintptr_t) g_obj + sizeof g_obj || (a & 7))
        return 0;
    memcpy(out, (void *) a, sizeof *out);
    return 1;
}
static struct sm_w g_w;
static struct sm_w *sm_wslot(unsigned long w) {
    (void) w;
    return &g_w;
}
static long long drag_now_ms(void) { return 1; }
static int g_marked, g_mark_calls;
static int sm_mark_row(struct sm_w *e, uintptr_t self, void *g, int row, int x0, int y0) {
    (void) e, (void) self, (void) g, (void) row, (void) x0, (void) y0;
    g_mark_calls++;
    return g_marked;
}

#include SM_SRC

enum {
    LIST,
    LISTBOX,
    CONTENT,
    ROWC,
    TITLE,
    OTHERBOX,
    OTHERROW
};
#define O(i) ((uintptr_t) g_obj[i])
static void set_parent(int i, uintptr_t p) { g_obj[i][3] = p; }                                /* +0x18 */
static void set_xy(int i, int x, int y) { g_obj[i][4] = (uint32_t) x | (uint64_t) y << 32; }   /* +0x20 */
static void set_wh(int i, int w, int h) { g_obj[i][5] = (uint32_t) w | (uint64_t) h << 32; }   /* +0x28 */

/* the track pane: list widget -> ListBox -> content -> row component -> title (art 52 px, then
 * the title to the row's right end) */
static void scene(void) {
    memset(g_obj, 0, sizeof g_obj);
    g_obj[LIST][0] = TRACKLIST_WIDGET_VT;
    g_obj[LIST][9] = O(LISTBOX); /* +0x48 */
    set_parent(CONTENT, O(LISTBOX));
    set_parent(ROWC, O(CONTENT));
    set_wh(ROWC, 560, 52);
    set_parent(TITLE, O(ROWC));
    set_xy(TITLE, 52, 0);
    set_wh(TITLE, 508, 52);
    /* the other pane: a playlist row's parent chain, never reaching the track list's ListBox */
    set_parent(OTHERROW, O(OTHERBOX));
    set_wh(OTHERROW, 616, 52);
    memset(g_tl, 0, sizeof g_tl);
    memset(g_tl_live, 0, sizeof g_tl_live);
    g_tl[5].w = O(LIST);
    g_tl[5].row = 3;
    g_tl[5].comp = O(TITLE);
    g_tl_live[5] = O(LIST);
    g_on_msg = 1;
    g_marked = 1;
    g_mark_calls = 0;
}

int main(void) {
    ut_suite = "smtitle";
    struct sm_tprep t;

    scene();
    memset(&t, 0, sizeof t);
    CHECK("a title under its list, its track has a mark: 2", sm_title_prep((void *) O(TITLE), &t) == 2);
    CHECK("the mark's place: the title's right end", t.w == O(LIST) && t.row == 3 && t.lw == 508 &&
                                                         t.x0 == 508 - SMK_INSET_TRACK - SMK_W &&
                                                         t.y0 == (52 - SMK_H) / 2);
    scene();
    g_marked = 0;
    CHECK("a title under its list, no mark: 1", sm_title_prep((void *) O(TITLE), &t) == 1);
    scene();
    CHECK("a label that was never registered: 0",
          sm_title_prep((void *) O(OTHERROW), &t) == 0 && g_mark_calls == 0);
    scene();
    g_tl_live[5] = 0;
    CHECK("the list was destroyed: 0", sm_title_prep((void *) O(TITLE), &t) == 0 && g_mark_calls == 0);
    scene();
    g_on_msg = 0;
    CHECK("off the message thread: 0", sm_title_prep((void *) O(TITLE), &t) == 0 && g_mark_calls == 0);
    scene();
    g_tl[5].row = -1;
    CHECK("the list is being dragged: a title, no mark", sm_title_prep((void *) O(TITLE), &t) == 1 &&
                                                             g_mark_calls == 0);
    scene();
    set_wh(TITLE, 300, 52);
    CHECK("a title that is not the row's right end: a title, no mark",
          sm_title_prep((void *) O(TITLE), &t) == 1 && g_mark_calls == 0);
    scene();
    g_obj[LIST][0] = TRACKLIST_WIDGET_VT + 8;
    CHECK("the list does not read as a track list: no mark",
          sm_title_prep((void *) O(TITLE), &t) == 1 && g_mark_calls == 0);

    /* the title's address now holds a label of the other pane; the list is still alive */
    scene();
    set_parent(TITLE, O(OTHERROW));
    CHECK("a freed title's address under another list: not a title",
          sm_title_prep((void *) O(TITLE), &t) == 0 && g_mark_calls == 0);
    scene();
    set_parent(TITLE, O(OTHERROW));
    g_tl[5].row = -1;
    CHECK("the same while the track list is dragged: not a title",
          sm_title_prep((void *) O(TITLE), &t) == 0 && g_mark_calls == 0);
    scene();
    set_parent(TITLE, 0);
    CHECK("the same with no parent at all: not a title",
          sm_title_prep((void *) O(TITLE), &t) == 0 && g_mark_calls == 0);

    return ut_summary();
}
