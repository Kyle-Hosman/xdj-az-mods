/* SPDX-License-Identifier: GPL-3.0-only */
/**
 * @file streaming_sort.c
 * @brief BPM and KEY sorting of a streaming service's track lists.
 *
 * EP147 switches the headings of a streaming list off, so a tap on them does nothing. Here #, BPM
 * and KEY are switched on for the lists this file can sort (the arrow and the reversing are then
 * EP147's own). A tap makes EP147 ask for the list again with that sort kind, but the part that
 * talks to the service never reads it, so the same order would come back. EP147 also asks for a
 * list a screenful at a time. With Extras > Streaming Sort on, a request that carries
 * the BPM or KEY kind is widened to the whole list, a step at a time (EP147's own streaming
 * library fetches the missing part and caches it), and the finished list is put in order before
 * EP147 stores it. TIDAL gives no keys, so its KEY heading stays off. Rows, cursor positions and the track a row loads are all read from that stored
 * list, so they stay together. A list that will not come whole is asked for again exactly as
 * EP147 did, so it shows unsorted instead of short.
 *
 * EP147 stores a list that finishes on the handler's own thread on the spot, while its list creator
 * still holds an iterator into the requests it waits for: asking for more there could move them. So
 * a list this file waits for always takes EP147's other way, the task it posts to that thread.
 *
 * The requests run on the service's request thread, the headings on EP147's screen threads; they
 * share nothing but the row's value (one atomic load). Nothing is asked of the service that EP147's library would not ask when
 * the list is scrolled to its end.
 *
 * EP147 2.00 only. Off by default. Kill switch: settings/azmod-streamsort.off (read at start-up).
 *
 * Entry points: install_streaming_sort.
 */
#include "stream_sort.h"

#ifndef SST_OFF_PATH
#define SST_OFF_PATH "/home/root/settings/azmod-streamsort.off"
#endif
#define SST_STEP 100    /* tracks the list grows by; a service page holds at most this many */
#define SST_MAX 1000    /* a longer list keeps the service's order: it would take too long to fetch */
#define SST_JOBS 8      /* lists being fetched at once (EP147 allows six per service) */
#define SST_CACHE 4096  /* tracks whose BPM and key are remembered, a power of two */

/* A service's request handling in EP147 2.00. The services are built from the same code, so the
 * structs below are the same for each. */
struct sst_service {
    const char *name;
    uintptr_t dispatch;  /* handler's request dispatcher (handler, message **, u32) */
    uintptr_t create;    /* list creator's request: see sst_create */
    uintptr_t done_slot; /* vtable slot of the task that stores a finished list */
    uintptr_t done;      /* what that slot holds */
    uintptr_t ready;     /* handler's "list created" (handler, id *, shared_ptr *) */
    uintptr_t away_slot; /* the handler's vtable slot "called from another thread" */
    uintptr_t away;      /* what that slot holds */
    uintptr_t info;      /* track info constructor (info, const juce::var *) */
    uint8_t blank;       /* 1 = that only fills an info whose Strings are there already */
    uint8_t item;        /* 1 = the track may be the "item" of what the finder has */
    uint8_t bpm_at, key_at;      /* in the info: int BPM, u8 key id (0 = the service has no keys) */
    uint8_t nstr, str[9];        /* the info's Strings */
    uint8_t nvec, vec[2];        /* and its vectors of Strings */
    uintptr_t track;     /* the String "track" the row builder passes the finder */
    unsigned media;      /* the browser's media kind */
    uint32_t tabs;       /* the browser tabs whose track lists this file can sort, SST_TAB_BIT each */
};
#define SST_TAB_BIT(kind) (1u << ((kind) - 0x30)) /* tab kinds 0x30..0x4f */
/* clang-format off */
#ifndef SST_SERVICES
#define SST_SERVICES \
    {"beatport", 0x12147f0, 0x120a760, 0x2b96168, 0x1217118, 0x1216a00, 0x2b95ed8, 0x7cc2f0, \
     0x1225698, 0, 0, 0x64, 0x38, 7, {0, 8, 0x10, 0x18, 0x40, 0x78, 0x80}, 2, {0x20, 0x48}, 0x3fd2648, \
     6, SST_TAB_BIT(0x3c) | SST_TAB_BIT(0x3d) | SST_TAB_BIT(0x3e) | SST_TAB_BIT(0x3f)}, \
    {"spotify", 0x118f7a8, 0x1185698, 0x2b884f8, 0x1192628, 0x1191f08, 0x2b894c0, 0x7cc2f0, \
     0x11820e8, 1, 0, 0x30, 0x28, 5, {0, 8, 0x38, 0x48, 0x50}, 1, {0x10}, 0x3fd0998, \
     11, SST_TAB_BIT(0x3e) | SST_TAB_BIT(0x47) | SST_TAB_BIT(0x48)}, \
    {"tidal", 0x11bd8d0, 0x11b3b40, 0x2b8e2d8, 0x11c0790, 0x11c0078, 0x2b8e048, 0x7cc2f0, \
     0x11ce0d0, 0, 1, 0x5c, 0, 9, {0, 8, 0x10, 0x38, 0x68, 0x70, 0x78, 0x80, 0x90}, 2, {0x18, 0x40}, 0x3fd1230, \
     7, SST_TAB_BIT(0x3e) | SST_TAB_BIT(0x40) | SST_TAB_BIT(0x41) | SST_TAB_BIT(0x42)},
#endif
#ifndef SST_STR_COPY
#define SST_STR_COPY 0x247c9d0 /* juce::String(String *, const String *) */
#define SST_STR_FREE 0x2469aa0 /* ~String */
#define SST_STR_INIT 0x247c9b0 /* String() */
#define SST_VAR_FREE 0x2466d00 /* ~var */
#define SST_PARSE    0x24b6ab0 /* var JSON::parse(const String *) through x8 */
#define SST_DELETE   0x426680  /* operator delete */
#define SST_RELEASE  0x6b5d88  /* shared_ptr control block: drop one owner */
#define SST_VAR_AT   0x24b22f0 /* const var & var::operator[] (const var *, const char *) */
#define SST_VAR_COPY 0x246f230 /* var(var *, const var *) */
#define SST_VAR_SET  0x246f8a0 /* var::operator= (var *, const var *) */
#define SST_VAR_OBJ  0x246f610 /* bool var::isObject (const var *) */
#define SST_ARG      0xf05680  /* int message argument (message, index) */
#endif
#ifndef SST_BUILD
#define SST_BUILD    0x20b1d78 /* BrowseDispDataCreator: one list's display data (this, u8 next) */
#define SST_TAB      0x1fd8258 /* the browser's current tab: shared_ptr * (browser data) */
#define SST_HEADS    0x1d39758 /* TrackListHeader: headings that sort on or off (this, u8 on) */
#define SST_COL_GET  0x25c6c80 /* TableHeaderComponent::isColumnVisible (this, id) */
#define SST_COL_SET  0x25f7ef0 /* setColumnFlags without a layout (this, id, flags) */
#endif
/* clang-format on */

/* EP147's structs, the parts read here */
struct sst_msg { /* a request: its arguments are 48-byte entries read through their own type */
    uint16_t type;
    uint8_t pad[0x26];
    uint8_t *args, *args_end;
};
_Static_assert(offsetof(struct sst_msg, args) == 0x28, "message arguments");
struct sst_item {
    uint32_t number, id; /* the # column, the library's track id */
    void *data, *data_ctl;
};
struct sst_list {
    uint32_t type, total;
    uint64_t limit; /* the list ends here even if the service has more (a Top 100) */
    uint32_t start, pad;
    void *artwork, *artwork_ctl;
    struct sst_item *items, *items_end, *items_cap;
};
_Static_assert(offsetof(struct sst_list, items) == 0x28 && sizeof(struct sst_item) == 24, "list");
struct sst_pending { /* a request the handler waits for */
    uint32_t ticket, creation;
    uint8_t pad[12];
};

struct sst_job {
    void *creator, *listener;
    void *url; /* a juce::String of our own; 0 = the job is free */
    uint32_t id, type, start, count, max, asked, got, seq;
    int kind; /* 0 = the plain request after giving up: nothing to do when it is done */
};
struct sst_seen {
    uint32_t id; /* 0 = empty */
    struct ss_track t;
};
struct sst_state { /* one per service: its request thread's own, the lock is for certainty */
    pthread_mutex_t lock;
    struct sst_job jobs[SST_JOBS];
    struct sst_seen seen[SST_CACHE];
    uint32_t seq;
    void (*dispatch)(void *, struct sst_msg **, uint32_t); /* EP147's own three */
    void *create;
    void (*done)(void *);
    void (*ready)(void *, const uint32_t *, void *const *, const uint32_t *);
    int (*away)(void *);
};
/* the sort kind the request being dispatched on this thread asks for (0 = none) */
static __thread int t_sst_kind;
/* 1 while EP147 is handed a finished list this file waits for */
static __thread int t_sst_post;

static void sst_log(const char *fmt, ...) {
    FILE *f = azlog_open("/tmp/azmod-streamsort.log", "a");
    if (!f)
        return;
    fprintf(f, "[%ld] ", (long) time(NULL));
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

#if defined(__aarch64__) && !defined(__APPLE__)
#define SST_HAVE_HOOK 1
/* fn(a0, a1, a2) with the result object built at out (x8). */
__attribute__((visibility("hidden"))) uint64_t sst_call8(uintptr_t fn, void *out, const void *a0,
                                                         const void *a1, const void *a2);
/* The creator's request as EP147 calls it, x8 given as the first argument. */
__attribute__((visibility("hidden"))) void sst_create_call(uint32_t *id, void *creator, const void *url,
                                                           uint32_t start, uint32_t count, uint32_t max,
                                                           const uint32_t *type, void *listener,
                                                           void *fn);
__asm__(".text\n.p2align 2\n"
        ".hidden sst_call8\n.type sst_call8, %function\nsst_call8:\n"
        "    stp x29, x30, [sp, #-16]!\n    mov x29, sp\n"
        "    mov x9, x0\n    mov x8, x1\n    mov x0, x2\n    mov x1, x3\n    mov x2, x4\n"
        "    blr x9\n    ldp x29, x30, [sp], #16\n    ret\n"
        ".size sst_call8, .-sst_call8\n"
        ".hidden sst_create_call\n.type sst_create_call, %function\nsst_create_call:\n"
        "    ldr x9, [sp]\n"
        "    stp x29, x30, [sp, #-16]!\n    mov x29, sp\n"
        "    mov x8, x0\n    mov x0, x1\n    mov x1, x2\n    mov w2, w3\n    mov w3, w4\n"
        "    mov w4, w5\n    mov x5, x6\n    mov x6, x7\n"
        "    blr x9\n    ldp x29, x30, [sp], #16\n    ret\n"
        ".size sst_create_call, .-sst_create_call\n");
#endif

#ifdef SST_HAVE_HOOK
static const struct sst_service SST_SERVICE[] = {SST_SERVICES};
#define SST_NSERVICES ((int) (sizeof SST_SERVICE / sizeof *SST_SERVICE))
static struct sst_state g_sst[SST_NSERVICES] = {
    [0 ... SST_NSERVICES - 1] = {.lock = PTHREAD_MUTEX_INITIALIZER}};

#define SST_FREE(fn, p) (((void (*)(void *))(fn))(p))

/* --- the BPM and key of one track, as EP147's own row builder gets them --- */
static struct ss_track sst_read(const struct sst_service *s, void *finder, const uint32_t *id) {
    struct ss_track t = {0, 0};
    void *json = 0;
    uintptr_t find = (*(uintptr_t **) finder)[3];
    sst_call8(find, &json, finder, id, (void *) s->track);
    if (json && *(const char *) json) {
        uint64_t var[2] = {0, 0}, in[24] = {0}; /* the largest info is 0x98 bytes */
        uint8_t *info = (uint8_t *) in;
        sst_call8(SST_PARSE, var, &json, 0, 0);
        if (s->item) {
            uint64_t item[2] = {0, 0};
            const void *at = ((const void *(*) (const void *, const char *) ) SST_VAR_AT)(var, "item");
            ((void (*)(void *, const void *)) SST_VAR_COPY)(item, at);
            if (((int (*)(const void *)) SST_VAR_OBJ)(item) & 0xff)
                ((void (*)(void *, const void *)) SST_VAR_SET)(var, item);
            SST_FREE(SST_VAR_FREE, item);
        }
        for (int i = 0; s->blank && i < s->nstr; i++)
            SST_FREE(SST_STR_INIT, info + s->str[i]);
        ((void (*)(void *, void *)) s->info)(info, var);
        SST_FREE(SST_VAR_FREE, var);
        int32_t bpm;
        memcpy(&bpm, info + s->bpm_at, sizeof bpm);
        t.bpm100 = bpm > 0 ? (unsigned) bpm : 0;
        t.key = s->key_at ? info[s->key_at] : 0;
        for (int i = 0; i < s->nstr; i++)
            SST_FREE(SST_STR_FREE, info + s->str[i]);
        for (int i = 0; i < s->nvec; i++) {
            void ***vec = (void ***) (void *) (info + s->vec[i]);
            for (void **p = vec[0]; p != vec[1]; p++)
                SST_FREE(SST_STR_FREE, p);
            if (vec[0])
                SST_FREE(SST_DELETE, vec[0]);
        }
    }
    if (json)
        SST_FREE(SST_STR_FREE, &json);
    return t;
}
/* the same through the memory; a track without either value is asked for again next time */
static struct ss_track sst_track(int k, void *finder, const uint32_t *id) {
    struct sst_seen *e = &g_sst[k].seen[(*id * 2654435761u >> 16) & (SST_CACHE - 1)];
    if (*id && e->id == *id)
        return e->t;
    struct ss_track t = sst_read(&SST_SERVICE[k], finder, id);
    if (t.bpm100 || t.key)
        *e = (struct sst_seen) {*id, t};
    return t;
}
/* One owner of a control block taken if it still has any: 0 = the object is gone. */
static int sst_hold(void *ctl) {
    int32_t *uses = (int32_t *) ((uint8_t *) ctl + 8), n = __atomic_load_n(uses, __ATOMIC_ACQUIRE);
    while (n > 0)
        if (__atomic_compare_exchange_n(uses, &n, n + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return 1;
    return 0;
}
/* Puts a finished list in order. 1 = done (also when the order did not change). */
static int sst_sort(int k, void *handler, struct sst_list *l, int kind) {
    uint8_t *reply = *(uint8_t **) ((uint8_t *) handler + 0xe0); /* builds the rows */
    size_t n = (size_t) (l->items_end - l->items);
    if (!reply || n < 2)
        return n < 2;
    void *finder = *(void **) (reply + 0x48), *ctl = *(void **) (reply + 0x50);
    if (!finder || !ctl || !sst_hold(ctl))
        return 0;
    struct ss_track *t = malloc(n * sizeof *t);
    unsigned *order = malloc(2 * n * sizeof *order);
    struct sst_item *was = malloc(n * sizeof *was);
    int ok = t && order && was;
    if (ok) {
        for (size_t i = 0; i < n; i++)
            t[i] = sst_track(k, finder, &l->items[i].id);
        if (ss_order(t, (unsigned) n, kind, 0, order, order + n)) {
            memcpy(was, l->items, n * sizeof *was);
            for (size_t i = 0; i < n; i++)
                l->items[i] = was[order[i]];
        }
    }
    free(t);
    free(order);
    free(was);
    SST_FREE(SST_RELEASE, ctl);
    return ok;
}

/* --- the requests --- */
static void sst_job_free(struct sst_job *j) {
    if (j->url)
        SST_FREE(SST_STR_FREE, &j->url);
    j->url = 0;
}
static uint32_t sst_ask(int k, const struct sst_job *j, uint32_t start, uint32_t count) {
    uint32_t id = 0;
    sst_create_call(&id, j->creator, &j->url, start, count, j->max, &j->type, j->listener,
                    g_sst[k].create);
    return id;
}
/* EP147 asks the service for rows start..start+count of url; the request's id goes to *id. */
static void sst_create(int k, void *creator, const void *url, uint32_t start, uint32_t count,
                       uint32_t max, const uint32_t *type, void *listener, uint32_t *id) {
    struct sst_state *g = &g_sst[k];
    if (!t_sst_kind || *type != 0 || !listener) {
        sst_create_call(id, creator, url, start, count, max, type, listener, g->create);
        return;
    }
    pthread_mutex_lock(&g->lock);
    struct sst_job *j = &g->jobs[0];
    for (int i = 0; i < SST_JOBS; i++) {
        if (!g->jobs[i].url) {
            j = &g->jobs[i];
            break;
        }
        if (g->jobs[i].seq < j->seq)
            j = &g->jobs[i]; /* the oldest: its list is stored as it comes, unsorted */
    }
    sst_job_free(j);
    *j = (struct sst_job) {.creator = creator, .listener = listener, .type = *type, .start = start, .count = count, .max = max, .kind = t_sst_kind, .seq = ++g->seq};
    ((void (*)(void *, const void *)) SST_STR_COPY)(&j->url, url);
    j->asked = max && max < SST_STEP ? max : SST_STEP;
    *id = j->id = sst_ask(k, j, 0, j->asked);
    if (!*id)
        sst_job_free(j);
    pthread_mutex_unlock(&g->lock);
}
static void sst_dispatch(int k, void *handler, struct sst_msg **msg, uint32_t type) {
    int kind = 0;
    const struct sst_msg *m = msg ? *msg : 0;
    /* a track list request: argument 1 is the sort kind */
    if (m && ((m->type >= 0x5100 && m->type <= 0x5108 && m->type != 0x5104) || m->type == 0x5202 || m->type == 0x5003) &&
        m->args_end - m->args >= 4 * 48 && az_value(AZF_STREAMING_SORT)) {
        kind = ((int (*)(const void *, int)) SST_ARG)(m, 1);
        if (kind != SS_KIND_BPM && kind != SS_KIND_KEY)
            kind = 0;
        if (kind == SS_KIND_KEY && !SST_SERVICE[k].key_at)
            kind = 0;
    }
    t_sst_kind = kind;
    g_sst[k].dispatch(handler, msg, type);
    t_sst_kind = 0;
}
/* A finished list is handed to the handler: one of ours is to be posted, not stored on the spot.
 * Spotify's handler takes a fourth argument, how the request went. */
static void sst_ready(int k, void *handler, const uint32_t *id, void *const *list, const uint32_t *res) {
    struct sst_state *g = &g_sst[k];
    int ours = 0;
    pthread_mutex_lock(&g->lock);
    for (int i = 0; i < SST_JOBS; i++)
        ours |= g->jobs[i].url && g->jobs[i].id == *id;
    pthread_mutex_unlock(&g->lock);
    t_sst_post = ours;
    g->ready(handler, id, list, res);
    t_sst_post = 0;
}
static int sst_away(int k, void *handler) { return t_sst_post ? 1 : g_sst[k].away(handler); }
/* A finished list, before EP147 answers with its length and stores it. 1 = asked for more: the
 * handler goes on waiting under the new id. */
static int sst_done(int k, void *task) {
    struct sst_state *g = &g_sst[k];
    struct sst_list *l = *(struct sst_list **) ((uint8_t *) task + 0x18);
    uint8_t *handler = *(uint8_t **) ((uint8_t *) task + 0x28);
    uint32_t id = *(uint32_t *) ((uint8_t *) task + 0x30);
    int again = 0;
    if (!handler)
        return 0;
    pthread_mutex_lock(&g->lock);
    struct sst_job *j = 0;
    for (int i = 0; i < SST_JOBS; i++)
        if (g->jobs[i].url && g->jobs[i].id == id)
            j = &g->jobs[i];
    if (j) {
        struct sst_pending *p = *(struct sst_pending **) (handler + 0x118),
                           *end = *(struct sst_pending **) (handler + 0x120);
        while (p != end && p->creation != id)
            p++;
        uint32_t n = l ? (uint32_t) (l->items_end - l->items) : 0, want = l ? l->total : 0;
        if (l && want > l->limit) /* the length EP147 shows: the smaller of the two */
            want = (uint32_t) l->limit;
        if (p != end && l && l->type == 0 && j->kind) {
            uint32_t next = 0;
            if (n < want) {
                int grew = n > j->got && want <= SST_MAX;
                j->got = n;
                j->asked = want - n > SST_STEP ? n + SST_STEP : want;
                if (!grew)
                    j->kind = 0; /* too long, or it does not come whole: as EP147 asked */
                next = grew ? sst_ask(k, j, 0, j->asked) : sst_ask(k, j, j->start, j->count);
            } else {
                int ok = sst_sort(k, handler, l, j->kind);
                sst_log("%s: %u of %u tracks, kind %d: %s\n", SST_SERVICE[k].name, n, want, j->kind,
                        ok ? "sorted" : "not sorted");
            }
            if (next) {
                j->id = p->creation = next;
                again = 1;
            }
        }
        if (!again)
            sst_job_free(j);
    }
    pthread_mutex_unlock(&g->lock);
    return again;
}

/* --- the headings --- */
/* the "headings sort" bool of a list this file sorts: EP147 writes 0 or 1 */
#define SST_HEADS_OURS 3
#define SST_HEADS_BPM 5 /* the same without KEY */
#define SST_AT(type, p, off) (*(type *) ((uint8_t *) (p) + (off)))
static void (*g_sst_build)(void *, unsigned);
static void (*g_sst_heads)(void *, unsigned);
/* what the headings are told for the list the browser shows, 0 = not a track list this file sorts */
static int sst_shown(void *browser) {
    if (!browser || !SST_AT(uint8_t, browser, 0x1e0) || !az_value(AZF_STREAMING_SORT))
        return 0;
    unsigned media = SST_AT(uint8_t, browser, 0x1e4) & 0x1f;
    void **ref = ((void **(*) (void *) ) SST_TAB)(browser), *tab = ref ? *ref : 0;
    if (!tab)
        return 0;
    unsigned kind = SST_AT(uint16_t, tab, 0x50), level = SST_AT(uint32_t, tab, 0x64);
    const uint8_t *levels = SST_AT(uint8_t *, tab, 0x68), *end = SST_AT(uint8_t *, tab, 0x70);
    if (level >= (size_t) (end - levels) / 40 || SST_AT(const uint16_t, levels, 40 * (size_t) level))
        return 0; /* not a list of tracks: EP147 would refuse the sort */
    for (int k = 0; k < SST_NSERVICES; k++)
        if (g_sst[k].dispatch && SST_SERVICE[k].media == media && kind >= 0x30 && kind < 0x50 &&
            SST_SERVICE[k].tabs & SST_TAB_BIT(kind))
            return SST_SERVICE[k].key_at ? SST_HEADS_OURS : SST_HEADS_BPM;
    return 0;
}
/* EP147's list for the screen, built: a value and the build it last changed in, per field. The
 * screen applies a field when its build differs, so an unchanged one keeps its old build. */
struct sst_field {
    uint8_t on, pad[7];
    uint64_t build;
};
static struct sst_field *sst_heads_of(void *data) {
    uint8_t *lists = SST_AT(uint8_t *, data, 0x80);
    return lists && SST_AT(int32_t, data, 0x90) > 0 ? (struct sst_field *) (lists + 0xa8) : 0;
}
static void sst_build(void *creator, unsigned next) {
    void *data = SST_AT(void *, creator, 0x10);
    if (next & 0xff) { /* the list beside the current one */
        g_sst_build(creator, next);
        return;
    }
    struct sst_field *f = sst_heads_of(data), was = {0, {0}, 0};
    if (f)
        was = *f;
    g_sst_build(creator, next);
    f = sst_heads_of(data);
    void *access = SST_AT(void *, creator, 8);
    int on = f && access ? sst_shown(SST_AT(void *, access, 8)) : 0;
    if (!on)
        return;
    f->on = (uint8_t) on;
    f->build = was.on == on ? was.build : SST_AT(uint64_t, data, 0xb0);
}
static void sst_heads(void *header, unsigned on) {
    g_sst_heads(header, on);
    on &= 0xff;
    if (on != SST_HEADS_OURS && on != SST_HEADS_BPM)
        return;
    /* the service has no order by title (5) or artist (6): no arrow that would do nothing */
    for (int id = 5; id <= 6; id++) {
        int shown = ((int (*)(void *, int)) SST_COL_GET)(header, id) & 1;
        ((void (*)(void *, int, int)) SST_COL_SET)(header, id, shown);
    }
    if (on == SST_HEADS_BPM) {
        int shown = ((int (*)(void *, int)) SST_COL_GET)(header, 8) & 1; /* KEY */
        ((void (*)(void *, int, int)) SST_COL_SET)(header, 8, shown);
    }
}

/* one pair of entry points per service: a hook has no argument to tell them apart */
#define SST_ENTRY(k)                                                                                 \
    static void sst_dispatch_##k(void *h, struct sst_msg **m, uint32_t t) {                          \
        sst_dispatch(k, h, m, t);                                                                    \
    }                                                                                                \
    static void sst_done_##k(void *task) {                                                           \
        if (!sst_done(k, task))                                                                      \
            g_sst[k].done(task);                                                                     \
    }                                                                                                \
    static void sst_ready_##k(void *h, const uint32_t *id, void *const *list, const uint32_t *res) { \
        sst_ready(k, h, id, list, res);                                                              \
    }                                                                                                \
    static int sst_away_##k(void *h) { return sst_away(k, h); }                                      \
    __attribute__((visibility("hidden"), used)) void sst_create_##k(                                 \
        void *c, const void *url, uint32_t start, uint32_t count, uint32_t max,                      \
        const uint32_t *type, void *listener, uint32_t *id) {                                        \
        sst_create(k, c, url, start, count, max, type, listener, id);                                \
    }                                                                                                \
    /* x0..x6 as EP147 set them, and x8 (where the id goes) as an eighth argument */                 \
    __attribute__((visibility("hidden"))) void sst_create_hook_##k(void);                            \
    __asm__(".text\n.p2align 2\n.hidden sst_create_hook_" #k                                         \
            "\n.type sst_create_hook_" #k ", %function\nsst_create_hook_" #k                         \
            ":\n    mov x7, x8\n    b sst_create_" #k "\n.size sst_create_hook_" #k                  \
            ", .-sst_create_hook_" #k "\n");
SST_ENTRY(0)
SST_ENTRY(1)
SST_ENTRY(2)
static void (*const SST_DISPATCH[])(void *, struct sst_msg **, uint32_t) = {sst_dispatch_0, sst_dispatch_1, sst_dispatch_2};
static void (*const SST_DONE[])(void *) = {sst_done_0, sst_done_1, sst_done_2};
static void (*const SST_READY[])(void *, const uint32_t *, void *const *, const uint32_t *) = {sst_ready_0, sst_ready_1, sst_ready_2};
static int (*const SST_AWAY[])(void *) = {sst_away_0, sst_away_1, sst_away_2};
static void (*const SST_CREATE[])(void) = {sst_create_hook_0, sst_create_hook_1, sst_create_hook_2};
_Static_assert(sizeof SST_DONE / sizeof *SST_DONE == sizeof SST_SERVICE / sizeof *SST_SERVICE,
               "an entry pair for each service");

static void install_streaming_sort(void) {
    if (g_ep147_build != EPB_V200)
        return; /* the addresses above are 2.00's */
    if (access(SST_OFF_PATH, F_OK) == 0) {
        sst_log("kill switch, no hook\n");
        return;
    }
    int any = 0;
    for (int k = 0; k < SST_NSERVICES; k++) {
        const struct sst_service *s = &SST_SERVICE[k];
        uintptr_t cur = 0, away = 0;
        if (!img_q(s->done_slot, &cur) || cur != s->done || !img_q(s->away_slot, &away) || away != s->away) {
            sst_log("%s: slots hold %lx, %lx: stock\n", s->name, (unsigned long) cur, (unsigned long) away);
            continue;
        }
        /* the last one in is what starts widening, so a failure before it leaves EP147 stock */
        g_sst[k].done = (void (*)(void *)) s->done;
        void *orig = 0;
        int a = azm_patch_vtable(s->done_slot, (void *) SST_DONE[k], &orig), b = 0, c = 0, d = 0, e = 0;
        g_sst[k].away = (int (*)(void *)) s->away;
        if (a == 1)
            d = azm_patch_vtable(s->away_slot, (void *) SST_AWAY[k], &orig);
        if (d == 1)
            e = azm_install_hook(s->ready, (void *) SST_READY[k], (void **) &g_sst[k].ready);
        if (e == 1)
            b = azm_install_hook(s->create, (void *) SST_CREATE[k], &g_sst[k].create);
        if (b == 1)
            c = azm_install_hook(s->dispatch, (void *) SST_DISPATCH[k], (void **) &g_sst[k].dispatch);
        sst_log("%s: done %d, away %d, ready %d, create %d, dispatch %d\n", s->name, a, d, e, b, c);
        any |= c == 1;
    }
    /* the headings last: a tap must find the sorting in place */
    int h = any && azm_install_hook(SST_HEADS, (void *) sst_heads, (void **) &g_sst_heads) == 1;
    int i = h && azm_install_hook(SST_BUILD, (void *) sst_build, (void **) &g_sst_build) == 1;
    sst_log("headings %d, list %d\n", h, i);
}
#else  /* a host building the tests without the AArch64 hooks */
static void install_streaming_sort(void) {}
#endif
