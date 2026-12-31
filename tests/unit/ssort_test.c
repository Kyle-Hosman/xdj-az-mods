/* SPDX-License-Identifier: GPL-3.0-only */
/* Streaming Sort (guest/azmod/streaming_sort.c) against a model of EP147's streaming request
 * handling: the dispatcher, the list creator (its id returned through x8), a service that serves
 * pages from its cache, and the task that stores a finished list. A BPM or KEY request ends in the
 * whole list, in order, each row still its own track; everything else reaches EP147 as it was
 * asked. SST_SRC = the file under test. */
#include "check.h"
#define OK(cond, name) CHECK(name, cond)
#define ONLY(cond, name) /* runs in every request: only a failure is a case */ \
    do {                                                                       \
        if (!(cond))                                                           \
            CHECK(name, 0);                                                    \
    } while (0)
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum {
    AZF_STREAMING_SORT = 3,
    EPB_V130 = 1,
    EPB_V200 = 2
};
static int g_row = 1, g_ep147_build = EPB_V200;
static int az_value(int f) { return f == AZF_STREAMING_SORT && g_row; }
static FILE *azlog_open(const char *p, const char *m) {
    (void) p, (void) m;
    return 0;
}
static char g_off[64];
#define SST_OFF_PATH g_off

/* juce::String: a char * of its own; the model counts the live ones */
static int g_strings, g_vars, g_infos, g_svc; /* g_svc: 0 Beatport, 1 Spotify, 2 TIDAL */
static void *str_new(const char *t) {
    g_strings++;
    return strdup(t);
}
static void m_str_copy(void **d, void *const *s) { *d = str_new(*s); }
static void m_str_free(void **s) {
    g_strings--;
    free(*s);
}
static void m_var_free(uint64_t *v) {
    g_vars--;
    v[0] = 0;
}
static void m_delete(void *p) { free(p); }
static int32_t g_ctl[4]; /* the finder's control block: owners at +8 */
static void m_release(void *c) { ((int32_t *) c)[2]--; }
static void m_parse(uint64_t *var, void *const *text) {
    int b = 0, k = 0;
    sscanf(*text, "%d %d", &b, &k);
    var[0] = (uint64_t) b | (uint64_t) (g_svc == 2 && b % 2) << 16, var[1] = (uint64_t) k;
    g_vars++;
}
__asm__(".text\n.p2align 2\n.type m_parse8, %function\n.type m_find8, %function\n.type m_create8, %function\n"
        ".hidden m_parse8\n.hidden m_find8\n.hidden m_create8\nm_parse8: mov x1, x0\n mov x0, x8\n b m_parse_c\n"
        "m_find8: mov x3, x8\n b m_find_c\n"
        "m_create8: mov x7, x8\n b m_create_c\n");
__attribute__((visibility("hidden"))) void m_parse8(void), m_find8(void), m_create8(void);
void m_parse_c(uint64_t *v, void *const *t);
void m_parse_c(uint64_t *v, void *const *t) { m_parse(v, t); }
/* a service's track info: where its Strings and vectors are, the BPM and the key */
static const struct {
    int size, str[10], vec[3], bpm, key;
} INFO[3] = {
    {0x90, {0, 8, 0x10, 0x18, 0x40, 0x78, 0x80, -1}, {0x20, 0x48, -1}, 0x64, 0x38},
    {0x58, {0, 8, 0x38, 0x48, 0x50, -1}, {0x10, -1}, 0x30, 0x28},
    {0x98, {0, 8, 0x10, 0x38, 0x68, 0x70, 0x78, 0x80, 0x90, -1}, {0x18, 0x40, -1}, 0x5c, 0},
};
static void m_str_init(void **d) { *d = str_new(""); }
static void m_info(int k, uint8_t *in, uint64_t *var) {
    ONLY(k == g_svc, "each service's own track info is read");
    if (k != 1) /* Spotify's only fills one that is there */
        memset(in, 0, (size_t) INFO[k].size);
    for (const int *at = INFO[k].str; *at >= 0; at++) {
        if (k == 1)
            m_str_free((void **) (in + *at));
        *(void **) (in + *at) = str_new("x");
    }
    for (const int *at = INFO[k].vec; *at >= 0; at++) {
        void **v = malloc(2 * sizeof *v);
        v[0] = str_new("a"), v[1] = str_new("b");
        *(void **) (in + *at) = v, *(void **) (in + *at + 8) = v + 2, *(void **) (in + *at + 16) = v + 2;
    }
    int32_t b = (int32_t) (var[0] & 0xffff);
    memcpy(in + INFO[k].bpm, &b, 4);
    if (INFO[k].key)
        in[INFO[k].key] = (uint8_t) var[1];
    else if (var[0] >> 16)
        b = 0, memcpy(in + INFO[k].bpm, &b, 4); /* TIDAL: the track was inside "item" */
    g_infos++;
}
static void m_info0(uint8_t *in, uint64_t *v) { m_info(0, in, v); }
static void m_info1(uint8_t *in, uint64_t *v) { m_info(1, in, v); }
static void m_info2(uint8_t *in, uint64_t *v) { m_info(2, in, v); }
/* a var of the model: BPM | 1 << 16 when the track is wrapped in "item"; its item is the track */
static uint64_t g_item[2];
static const void *m_var_at(const uint64_t *v, const char *name) {
    ONLY(!strcmp(name, "item"), "only the item is asked for");
    g_item[0] = v[0] >> 16 ? v[0] & 0xffff : 0, g_item[1] = v[1];
    return g_item;
}
static void m_var_copy(uint64_t *d, const uint64_t *v) { d[0] = v[0], d[1] = v[1], g_vars++; }
static void m_var_set(uint64_t *d, const uint64_t *v) { d[0] = v[0], d[1] = v[1]; }
static int m_var_obj(const uint64_t *v) { return 0x7700 | (v[0] != 0); } /* a bool: the low byte */
/* the service: g_total tracks, a request never adds more than g_page to its cache */
#define MAXT 2600
static int g_bpm_of[MAXT + 1], g_key_of[MAXT + 1];
static uint32_t g_total, g_says, g_limit = 1000, g_page = 100, g_cached, g_stuck = ~0u;
static int g_lookups;
static const void *g_kind_seen;
void m_find_c(void *self, const uint32_t *id, const void *kind, void **out);
void m_find_c(void *self, const uint32_t *id, const void *kind, void **out) {
    char t[32] = "";
    (void) self;
    g_lookups++;
    g_kind_seen = kind;
    uint32_t i = *id - 5000;
    if (i < g_total && (g_bpm_of[i] || g_key_of[i]))
        snprintf(t, sizeof t, "%d %d", g_bpm_of[i], g_key_of[i]);
    *out = str_new(t);
}

/* the handler, its creator, one waiting request, the stored list */
static uint8_t H[0x200], REPLY[0x80];
static struct {
    uint32_t ticket, creation;
    uint8_t pad[12];
} g_pend[4];
static uint32_t g_next_id, g_asks, g_ask_start, g_ask_count;
static uint32_t g_ask_log[64][2];
static int g_fail_create, g_walking;
void m_create_c(void *, void *const *, uint32_t, uint32_t, uint32_t, const uint32_t *, void *, uint32_t *);
void m_create_c(void *cr, void *const *url, uint32_t start, uint32_t count, uint32_t max,
                const uint32_t *type, void *lis, uint32_t *id) {
    ONLY(!g_walking, "nothing is asked while the creator walks its requests");
    ONLY(cr == H + 1 && !strcmp(*url, "/v4/list") && max == g_limit && *type < 9 && lis == H + 0xc8,
         "the creator is called as EP147 calls it");
    if (g_asks < 64)
        g_ask_log[g_asks][0] = start, g_ask_log[g_asks][1] = count;
    g_asks++;
    g_ask_start = start, g_ask_count = count;
    *id = g_fail_create ? 0 : ++g_next_id;
}
static uint32_t g_type;
static uintptr_t g_create_entry[3];
struct sst_msg;
static int m_arg(const void *m, int i) { return *(int *) (*(uint8_t **) ((uint8_t *) m + 0x28) + 48 * i); }
__attribute__((visibility("hidden"))) void t_create(uintptr_t fn, uint32_t *id, void *cr, void *url, uint64_t startcount, uint32_t max,
                                                    uint32_t *type, void *lis);
__asm__(".text\n.p2align 2\n.type t_create, %function\n.hidden t_create\nt_create: stp x29, x30, [sp, #-16]!\n mov x29, sp\n mov x9, x0\n mov x8, x1\n mov x0, x2\n"
        " mov x1, x3\n mov w2, w4\n lsr x3, x4, #32\n mov w4, w5\n mov x5, x6\n mov x6, x7\n blr x9\n"
        " ldp x29, x30, [sp], #16\n ret\n");
static void m_dispatch(void *h, struct sst_msg **msg, uint32_t type) {
    void *url = str_new("/v4/list");
    uint32_t id = 77;
    (void) type;
    ONLY(h == H, "the dispatcher gets its handler");
    t_create(g_create_entry[g_svc], &id, H + 1, &url, (uint64_t) (unsigned) m_arg(*msg, 3) << 32 | (unsigned) m_arg(*msg, 2),
             g_limit, &g_type, H + 0xc8);
    m_str_free(&url);
    g_pend[0].ticket = 9, g_pend[0].creation = id;
    *(void **) (H + 0x118) = g_pend, *(void **) (H + 0x120) = (uint8_t *) g_pend + 20;
}
static int g_stored;
static void m_done(void *task) {
    (void) task;
    g_stored++;
}
static uintptr_t g_slot[3], g_away_slot[3];
/* the handler is told of a finished list inside the creator's walk of its requests: on the
 * handler's own thread it stores the list there and then, else it posts the task */
struct m_task {
    void *vt;
    uint64_t a, b;
    void *list, *ctl, *h;
    uint32_t id, type;
};
static struct m_task g_task;
static int g_posted, g_apart, g_on_the_spot;
static int m_away(void *h) { return (void) h, g_apart; }
static const uint32_t g_res = 0;
static void m_ready(void *h, const uint32_t *id, void *const *list, const uint32_t *res) {
    ONLY(res == &g_res, "how the request went is passed on");
    if (((int (*)(void *)) g_away_slot[g_svc])(h)) {
        g_task = (struct m_task) {0, 0, 0, list[0], list[1], h, *id, 0};
        g_posted = 1;
    } else {
        g_stored++;
        g_on_the_spot++;
    }
}
static int img_q(uintptr_t a, uintptr_t *v) {
    *v = *(uintptr_t *) a;
    return 1;
}
static int g_patches;
static int azm_patch_vtable(uintptr_t a, void *h, void **o) {
    *o = *(void **) a, *(void **) a = h;
    g_patches++;
    return 1;
}
static uintptr_t g_dispatch_entry[3], g_build_entry, g_heads_entry, g_ready_entry[3];
static int azm_install_hook(uintptr_t f, void *h, void **o);

#define M_SVC(k, name, blank, item)                                                                  \
    name, (uintptr_t) m_dispatch, (uintptr_t) m_create8, (uintptr_t) &g_slot[k], (uintptr_t) m_done, \
        (uintptr_t) m_ready, (uintptr_t) &g_away_slot[k], (uintptr_t) m_away, (uintptr_t) m_info##k, blank, item
static char g_track[3];
#define SST_SERVICES                                                                                                                        \
    {M_SVC(0, "beatport", 0, 0), 0x64, 0x38, 7, {0, 8, 0x10, 0x18, 0x40, 0x78, 0x80}, 2, {0x20, 0x48}, (uintptr_t) &g_track[0], 6, 0xf000}, \
        {M_SVC(1, "spotify", 1, 0), 0x30, 0x28, 5, {0, 8, 0x38, 0x48, 0x50}, 1, {0x10}, (uintptr_t) &g_track[1], 11, 0x1804000},            \
        {M_SVC(2, "tidal", 0, 1), 0x5c, 0, 9, {0, 8, 0x10, 0x38, 0x68, 0x70, 0x78, 0x80, 0x90}, 2, {0x18, 0x40}, (uintptr_t) &g_track[2], 7, 0x74000},
static uintptr_t f_m_str_copy = (uintptr_t) m_str_copy;
#define SST_STR_COPY f_m_str_copy
static uintptr_t f_m_str_free = (uintptr_t) m_str_free;
#define SST_STR_FREE f_m_str_free
static uintptr_t f_m_var_free = (uintptr_t) m_var_free;
#define SST_VAR_FREE f_m_var_free
#define SST_PARSE ((uintptr_t) m_parse8)
static uintptr_t f_m_delete = (uintptr_t) m_delete;
#define SST_DELETE f_m_delete
static uintptr_t f_m_release = (uintptr_t) m_release;
#define SST_RELEASE f_m_release
static uintptr_t f_m_str_init = (uintptr_t) m_str_init, f_m_var_at = (uintptr_t) m_var_at, f_m_var_copy = (uintptr_t) m_var_copy,
                 f_m_var_set = (uintptr_t) m_var_set, f_m_var_obj = (uintptr_t) m_var_obj;
#define SST_STR_INIT f_m_str_init
#define SST_VAR_AT f_m_var_at
#define SST_VAR_COPY f_m_var_copy
#define SST_VAR_SET f_m_var_set
#define SST_VAR_OBJ f_m_var_obj
static uintptr_t f_m_arg = (uintptr_t) m_arg;
#define SST_ARG f_m_arg
/* the screen's side: a browser with one tab, the display data EP147 builds, a list's header */
static uint8_t BROWSER[0x300], TAB[0x80], LEVELS[3 * 40], DATA[0xc0], LISTS[2 * 0x200];
static void *g_tab = TAB, *ACCESS[2] = {0, BROWSER}, *CREATOR[3] = {0, ACCESS, DATA};
static int g_stock_on, g_flags[9], g_heads_arg;
static void **m_tab(void *b) {
    ONLY(b == BROWSER, "the tab is asked of the browser");
    return &g_tab;
}
static void m_build(void *c, unsigned next) { /* EP147: a changed value takes the build's number */
    (void) c;
    uint8_t *l = LISTS + 0x200 * (next & 0xff);
    *(void **) (DATA + 0x80) = LISTS;
    if (*(int *) (DATA + 0x90) <= (int) next) *(int *) (DATA + 0x90) = (int) next + 1;
    if (l[0xa8] != g_stock_on) {
        l[0xa8] = (uint8_t) g_stock_on;
        memcpy(l + 0xb0, DATA + 0xb0, 8);
    }
}
static void m_heads(void *h, unsigned on) {
    (void) h;
    g_heads_arg = (int) on;
    static const int ids[] = {3, 5, 6, 7, 8};
    for (int i = 0; i < 5; i++) g_flags[ids[i]] = (g_flags[ids[i]] & 1) | (on & 0xff ? 0x10 : 0);
}
static int m_col_get(void *h, int id) { return (void) h, g_flags[id] & 1; }
static void m_col_set(void *h, int id, int fl) { (void) h, g_flags[id] = fl; }
#define SST_BUILD ((uintptr_t) m_build)
#define SST_TAB ((uintptr_t) m_tab)
#define SST_HEADS ((uintptr_t) m_heads)
#define SST_COL_GET ((uintptr_t) m_col_get)
#define SST_COL_SET ((uintptr_t) m_col_set)
#include SST_SRC

static int azm_install_hook(uintptr_t f, void *h, void **o) {
    static int nc, nr, nd; /* the services come in their order */
    *o = (void *) f;
    g_patches++;
    if (f == (uintptr_t) m_create8)
        g_create_entry[nc++] = (uintptr_t) h;
    else if (f == (uintptr_t) m_ready)
        g_ready_entry[nr++] = (uintptr_t) h;
    else if (f == (uintptr_t) m_build)
        g_build_entry = (uintptr_t) h;
    else if (f == (uintptr_t) m_heads)
        g_heads_entry = (uintptr_t) h;
    else
        g_dispatch_entry[nd++] = (uintptr_t) h;
    return 1;
}

/* one request to its end: what a screen asks, and the list EP147 stores */
static struct sst_list L;
static uint32_t g_rounds;
static void ask(uint16_t type, int kind, uint32_t start, uint32_t count) {
    static uint8_t args[4 * 48];
    struct sst_msg m = {.type = type, .args = args, .args_end = args + sizeof args}, *pm = &m;
    int v[4] = {0, kind, (int) start, (int) count};
    for (int i = 0; i < 4; i++)
        memcpy(args + 48 * i, &v[i], 4);
    g_asks = 0, g_stored = 0, g_on_the_spot = 0;
    ((void (*)(void *, struct sst_msg **, uint32_t)) g_dispatch_entry[g_svc])(H, &pm, 0);
    for (g_rounds = 0; g_pend[0].creation && !g_stored && g_rounds < 60; g_rounds++) {
        uint32_t end = g_ask_start + g_ask_count;
        if (end > g_total) end = g_total;
        if (end > g_stuck) end = g_stuck;
        if (end > g_cached) g_cached = end - g_cached > g_page ? g_cached + g_page : end;
        if (end > g_cached) end = g_cached;
        uint32_t n = end > g_ask_start ? end - g_ask_start : 0;
        free(L.items);
        L = (struct sst_list) {.type = g_type, .total = g_says ? g_says : g_total, .limit = g_limit, .start = g_ask_start};
        L.items = malloc((n + 1) * sizeof *L.items);
        L.items_end = L.items + n;
        for (uint32_t i = 0; i < n; i++)
            L.items[i] = (struct sst_item) {g_ask_start + i + 1, 5000 + g_ask_start + i, 0, (void *) (uintptr_t) (g_ask_start + i)};
        void *list[2] = {&L, 0};
        uint32_t id = g_pend[0].creation;
        g_posted = 0, g_walking = 1;
        ((void (*)(void *, const uint32_t *, void *const *, const uint32_t *)) g_ready_entry[g_svc])(H, &id, list, &g_res);
        g_walking = 0;
        if (g_posted)
            ((void (*)(void *)) g_slot[g_svc])(&g_task);
    }
}
static int rows(void) { return (int) (L.items_end - L.items); }
static int sorted(const int *v) { /* ascending, none last, ties in the service's order, rows whole */
    for (int i = 0; i < rows(); i++) {
        uint32_t t = L.items[i].id - 5000;
        if (L.items[i].number != t + 1 || (uintptr_t) L.items[i].data_ctl != t)
            return 0;
        if (!i) continue;
        uint32_t p = L.items[i - 1].id - 5000;
        int a = v[p], b = v[t];
        if ((!a && b) || (a && b && a > b) || (a == b && p > t))
            return 0;
    }
    return 1;
}
static void fill(uint32_t n) {
    g_total = n, g_cached = 0, g_stuck = ~0u;
    memset(g_sst[g_svc].seen, 0, sizeof g_sst[g_svc].seen);
    for (uint32_t i = 0; i < n; i++) {
        g_bpm_of[i] = rand() % 9 ? 80 + rand() % 90 : 0;
        g_key_of[i] = rand() % 7 ? 1 + rand() % 24 : 0;
    }
}
/* the screen builds list `next` again; what the headings are told, -1 = nothing changed */
static int build(int media, int tab, int level, unsigned next) {
    static uint64_t seen[2];
    uint64_t v;
    ++*(uint64_t *) (DATA + 0xb0);
    BROWSER[0x1e0] = media != 0, BROWSER[0x1e4] = (uint8_t) (0x40 | media);
    *(uint16_t *) (TAB + 0x50) = (uint16_t) tab;
    *(uint32_t *) (TAB + 0x64) = (uint32_t) level;
    *(void **) (TAB + 0x68) = LEVELS, *(void **) (TAB + 0x70) = LEVELS + sizeof LEVELS;
    g_stock_on = tab < 0x3c || tab > 0x48;
    ((void (*)(void *, unsigned)) g_build_entry)(CREATOR, next);
    memcpy(&v, LISTS + 0x200 * next + 0xb0, 8);
    if (v == seen[next]) return -1;
    seen[next] = v;
    return LISTS[0x200 * next + 0xa8];
}
static void headings(void) {
    LEVELS[0] = 2, LEVELS[80] = 2; /* level 0 the playlists, level 1 the tracks, level 2 other */
    OK(build(6, 0x3e, 1, 0) == 3, "a Beatport playlist's headings sort");
    OK(build(6, 0x3e, 1, 0) == -1, "built again: nothing changed for the screen");
    OK(build(6, 0x3e, 1, 1) != 3, "the list beside it is EP147's");
    OK(build(1, 0x05, 1, 0) == 1, "on to a USB list: EP147's headings");
    OK(build(6, 0x3c, 1, 0) == 3, "back to Beatport");
    OK(build(8, 0x3e, 1, 0) == 0, "another service: off, as EP147 has it");
    OK(build(11, 0x3e, 1, 0) == 3 && build(11, 0x47, 1, 0) == -1 && build(11, 0x48, 1, 0) == -1, "Spotify's playlists too");
    OK(build(11, 0x3c, 1, 0) == 0 && build(11, 0x40, 1, 0) != 3, "but not a tab Spotify has no tracks in");
    OK(build(7, 0x3e, 1, 0) == 5 && build(7, 0x40, 1, 0) == -1 && build(7, 0x42, 1, 0) == -1, "TIDAL's: BPM without KEY");
    OK(build(6, 0x3e, 1, 0) == 3, "from TIDAL to Beatport: KEY again");
    OK(build(7, 0x43, 1, 0) == 0, "a tab TIDAL has no tracks in");
    OK(build(6, 0x40, 1, 0) != 3 && build(6, 0x12, 1, 0) != 3, "a tab this does not sort");
    OK(build(6, 0x3e, 0, 0) != 3 && build(6, 0x3e, 2, 0) != 3 && build(6, 0x3e, 3, 0) != 3, "not a list of tracks");
    build(6, 0x3e, 1, 0);
    g_row = 0;
    OK(build(6, 0x3e, 1, 0) == 0, "row off: EP147's headings");
    g_row = 1;
    g_tab = 0;
    OK(build(6, 0x3e, 1, 0) != 3, "no tab");
    g_tab = TAB;
    void (*heads)(void *, unsigned) = (void (*)(void *, unsigned)) g_heads_entry;
    for (int i = 0; i < 9; i++) g_flags[i] = i != 6;
    heads(H, 3);
    OK(g_flags[3] == 0x11 && g_flags[7] == 0x11 && g_flags[8] == 0x11, "#, BPM and KEY can be tapped");
    OK(g_flags[5] == 1 && g_flags[6] == 0, "title and artist cannot, shown or hidden");
    heads(H, 5);
    OK(g_flags[3] == 0x11 && g_flags[7] == 0x11 && g_flags[8] == 1 && g_flags[5] == 1, "TIDAL: # and BPM, not KEY");
    heads(H, 1);
    OK(g_flags[5] == 0x11 && g_flags[6] == 0x10, "a USB list: all of them, as EP147 has it");
    heads(H, 0);
    OK(g_flags[7] == 1 && g_flags[5] == 1, "off: none");
}
static void requests(void) {
    g_lookups = 0;
    fill(37);
    ask(0x5103, 0, 0, 15);
    OK(g_asks == 1 && g_ask_count == 15 && rows() == 15 && g_stored == 1 && !g_lookups, "the service's own order: as asked");
    OK(g_on_the_spot == 1, "and stored on the spot, as EP147 does");
    g_row = 0;
    ask(0x5103, SS_KIND_BPM, 15, 15);
    OK(g_asks == 1 && g_ask_start == 15 && g_ask_count == 15 && !g_lookups, "row off: as asked");
    g_row = 1;
    ask(0x5104, SS_KIND_BPM, 0, 15);
    OK(g_ask_count == 15 && !g_lookups, "a search is left alone");
    ask(0x5103, 1, 0, 15);
    OK(g_ask_count == 15 && !g_lookups, "another sort kind is left alone");
    g_type = 2;
    ask(0x5103, SS_KIND_BPM, 0, 15);
    OK(g_ask_count == 15 && !g_lookups, "a list of playlists is left alone");
    g_type = 0;

    ask(0x5103, SS_KIND_BPM, 0, 15);
    OK(rows() == 37 && sorted(g_bpm_of) && g_stored == 1 && L.start == 0, "37 tracks by BPM");
    OK(!g_on_the_spot && !t_sst_post, "a sorted list takes the posted task");
    OK(g_kind_seen == (void *) &g_track[g_svc], "the finder is asked for a track");
    int known = g_lookups;
    if (g_svc == 2) {
        ask(0x5103, SS_KIND_KEY, 0, 15);
        OK(g_asks == 1 && g_ask_count == 15 && rows() == 15 && g_lookups == known, "TIDAL has no keys: as asked");
    } else {
        ask(0x5103, SS_KIND_KEY, 0, 15);
        OK(rows() == 37 && sorted(g_key_of), "37 tracks by KEY");
        OK(g_lookups - known < 5, "the second sort remembers the tracks' values");
        uint32_t first = L.items[0].id;
        ask(0x5103, SS_KIND_KEY, 30, 15);
        OK(rows() == 37 && L.start == 0 && L.items[0].id == first && sorted(g_key_of), "a scroll gets the same order");
    }
    for (uint16_t type = 0x5106; g_svc == 2 && type <= 0x5108; type++) {
        ask(type, SS_KIND_BPM, 0, 15);
        ONLY(rows() == 37 && sorted(g_bpm_of), "TIDAL's album, artist and mix lists by BPM");
    }
    fill(230);
    ask(0x5202, SS_KIND_BPM, 0, 15);
    OK(rows() == 230 && sorted(g_bpm_of) && g_rounds == 3 && g_stored == 1, "230 tracks in three pages, stored once");
    g_apart = 1;
    ask(0x5202, SS_KIND_BPM, 45, 15);
    OK(rows() == 230 && sorted(g_bpm_of), "scrolled in 230, finished on another thread");
    ask(0x5103, 0, 0, 15);
    OK(g_posted && rows() == 15 && g_stored == 1, "there the service's own order is posted too");
    g_apart = 0;
    fill(100);
    g_says = 1000, g_limit = 100; /* what Beatport's Top 100 answers */
    ask(0x5100, SS_KIND_BPM, 0, 25);
    OK(rows() == 100 && sorted(g_bpm_of) && g_stored == 1, "a Top 100 of a service that has 1000");
    ask(0x5100, SS_KIND_BPM, 75, 25);
    OK(rows() == 100 && sorted(g_bpm_of) && L.start == 0, "its last rows");
    g_says = 0, g_limit = 1000;
    fill(230);
    g_page = 50;
    ask(0x5103, SS_KIND_BPM, 0, 15);
    OK(rows() == 230 && sorted(g_bpm_of) && g_stored == 1, "a service that gives 50 at a time");
    g_page = 100;
    fill(400);
    g_page = 50;
    g_stuck = 130;
    ask(0x5103, SS_KIND_BPM, 15, 15);
    OK(g_stored == 1 && rows() == 15 && L.start == 15 && L.items[0].id == 5015, "a list that stops short: as EP147 asked");
    g_page = 100;
    fill(1);
    ask(0x5103, SS_KIND_BPM, 0, 15);
    OK(rows() == 1 && g_stored == 1, "one track");
    fill(0);
    ask(0x5103, SS_KIND_BPM, 0, 15);
    OK(rows() == 0 && g_stored == 1, "no tracks");
    fill(60);
    g_ctl[2] = 0;
    ask(0x5103, SS_KIND_BPM, 0, 15);
    OK(g_stored == 1 && rows() == 60 && L.items[7].id == 5007 && g_ctl[2] == 0, "the service signed out: stored unsorted");
    g_ctl[2] = 1;
    g_fail_create = 1;
    ask(0x5103, SS_KIND_BPM, 0, 15);
    OK(g_pend[0].creation == 0, "a refused request gives EP147 its 0");
    g_fail_create = 0;
    /* requests EP147 never sees finished do not pile up */
    for (int i = 0; i < 40; i++) {
        g_pend[0].creation = 0;
        g_stored = 1;
        ask(0x5103, SS_KIND_BPM, 0, 15);
    }
}
/* more than this file sorts: Beatport's lists end at 1000, the others' do not */
static void long_lists(void) {
    fill(1000);
    ask(0x5103, SS_KIND_BPM, 0, 15);
    OK(rows() == 1000 && sorted(g_bpm_of) && g_stored == 1, "1000 tracks");
    fill(2500);
    g_cached = 1300; /* scrolled down to there */
    ask(0x5103, SS_KIND_BPM, 1200, 15);
    if (g_limit == 1000)
        OK(rows() == 1000 && sorted(g_bpm_of) && g_ask_count == 1000, "2500 tracks: EP147's 1000");
    else
        OK(rows() == 15 && L.start == 1200 && L.items[0].id == 6200 && g_asks == 2 && g_stored == 1, "2500 tracks: as EP147 asked");
}
int main(void) {
    static uintptr_t fvt[4];
    static void *finder = fvt;
    ut_suite = "streaming sort";
    setvbuf(stdout, 0, _IOLBF, 0);
    srand(5);
    snprintf(g_off, sizeof g_off, "/tmp/sst-off-%d", (int) getpid());
    fvt[3] = (uintptr_t) m_find8;
    *(void **) (H + 0xe0) = REPLY;
    *(void **) (REPLY + 0x48) = &finder, *(void **) (REPLY + 0x50) = g_ctl;
    g_ctl[2] = 1;
    for (int k = 0; k < 3; k++) g_slot[k] = (uintptr_t) m_done, g_away_slot[k] = (uintptr_t) m_away;

    fclose(fopen(g_off, "w"));
    install_streaming_sort();
    OK(g_patches == 0, "the kill switch installs nothing");
    unlink(g_off);
    g_ep147_build = EPB_V130;
    install_streaming_sort();
    OK(g_patches == 0, "1.30 installs nothing");
    g_ep147_build = EPB_V200;
    for (int k = 0; k < 3; k++) g_slot[k] = 1234;
    install_streaming_sort();
    OK(g_patches == 0, "slots that hold something else are left alone");
    for (int k = 0; k < 3; k++) g_slot[k] = (uintptr_t) m_done, g_away_slot[k] = 1234;
    install_streaming_sort();
    OK(g_patches == 0, "nor when the thread check's slots do");
    for (int k = 0; k < 3; k++) g_away_slot[k] = (uintptr_t) m_away;
    install_streaming_sort();
    OK(g_patches == 17, "2.00: five for each service and the headings");
    headings();

    for (g_svc = 0; g_svc < 3; g_svc++) {
        g_limit = 1000;
        requests();
        g_limit = g_svc ? 10000 : 1000;
        long_lists();
    }
    OK(g_ctl[2] == 1, "the finder is given back");
    OK(g_strings == 0 && g_vars == 0, "every String and var is freed");
    if (g_strings || g_vars) printf("  strings %d vars %d\n", g_strings, g_vars);
    free(L.items);
    return ut_summary();
}
