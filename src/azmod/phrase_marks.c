/* SPDX-License-Identifier: GPL-3.0-only */
/* ---- Phrase marks: the Phase Meter's yellow downbeat every 8 bars, and its bar count ----------
 * Phase Meter > 8-Bar Count. Included by extras.c, before the meter. It rides
 * stem_marks.c's worker (phr_poll, from its loop), library connections (sm_db_for) and lock
 * (g_sm_mu), as the Vocal Indicator does.
 *
 * Data: the beat grid of the track's ANLZ0000.DAT (phr_anlz.h). The worker polls each deck's
 * loaded track (azstem's deck snapshot: content_id and title) and finds its analysis path in the
 * library of every stick that holds (content_id, title). Two sticks that disagree, or anything
 * unreadable: no marks and no count, and the meter shows its plain downbeats. */
#include "phr_anlz.h"
#include "../common/azdeckinfo.h"

#define PHR_POLL_MS 250
#define PHR_FILE_MAX (64u << 20)

static int pm_count_on(void);
/* Under g_sm_mu. st: 0 nothing, 2 known, 3 no grid. */
static struct phr_deck {
    unsigned cid;
    int st;
    char title[160];
    struct phr_track t;
} g_phr[AZMOD_STEM_DECKS];

/* worker: the beat grid of the analysis file at the library's path adp */
static int phr_file(const char *mount, const char *adp, struct phr_track *t) {
    char p[700];
    if (snprintf(p, sizeof p, "%s%s", mount, adp) >= (int) sizeof p)
        return -1;
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    struct stat sb;
    int r = fstat(fd, &sb) == 0 && sb.st_size > 0
                ? phr_grid(ph_pread, &fd, (uint64_t) sb.st_size, PHR_FILE_MAX, t)
                : -1;
    close(fd);
    return r;
}
/* worker: (cid, title) on every stick: 1 = known (t filled, t->ms to free), 0 = no marks */
static int phr_resolve(unsigned cid, const char *title, struct phr_track *t, FILE *lg) {
    DIR *rd = opendir("/media/usb");
    if (!rd)
        return 0;
    struct dirent *de;
    int hits = 0, bad = 0;
    struct phr_track a = {0};
    while ((de = readdir(rd)) && !bad) {
        if (de->d_name[0] == '.')
            continue;
        char mount[128];
        if (snprintf(mount, sizeof mount, "/media/usb/%s", de->d_name) >= (int) sizeof mount)
            continue;
        void *db = sm_db_for(mount, lg);
        if (!db)
            continue;
        void *st = 0;
        if (g_sq.prepare(db,
                         "SELECT analysisDataFilePath FROM content WHERE content_id = ?1 "
                         "AND title = ?2",
                         -1, &st, 0) != 0 ||
            !st) {
            bad++;
            break;
        }
        g_sq.bind_int64(st, 1, cid);
        g_smsq.bind_text(st, 2, title, -1, (void *) -1 /* SQLITE_TRANSIENT */);
        while (!bad && g_sq.step(st) == SQLITE_ROW) {
            const char *ap = (const char *) g_sq.column_text(st, 0);
            struct phr_track b = {0};
            int k = ap && ap[0] == '/' ? phr_file(mount, ap, &b) : -1;
            if (lg)
                fprintf(lg, "  grid cid=%u %s%s -> %d, %u beats, beat 1 at %u\n", cid, mount,
                        ap ? ap : "-", k, b.n, b.first);
            if (k <= 0) {
                bad++;
            } else if (!hits) {
                a = b;
                hits++;
                continue;
            } else if (b.n != a.n || b.first != a.first ||
                       memcmp(b.ms, a.ms, a.n * sizeof *a.ms)) {
                bad++;
            }
            free(b.ms);
        }
        g_sq.finalize(st);
    }
    closedir(rd);
    if (!hits || bad) {
        free(a.ms);
        return 0;
    }
    *t = a;
    return 1;
}
static void phr_set(int d, unsigned cid, const char *title, int st, const struct phr_track *t) {
    sm_lock();
    struct phr_deck *e = &g_phr[d];
    uint32_t *old = e->t.ms;
    e->cid = cid;
    snprintf(e->title, sizeof e->title, "%s", title);
    e->st = st;
    if (t)
        e->t = *t;
    else
        memset(&e->t, 0, sizeof e->t);
    sm_unlock();
    free(old);
}
/* worker: each deck's loaded track, at most every PHR_POLL_MS. Off = everything let go. */
static void phr_poll(void) {
    static long long at;
    static azstem_deck_snapshot_fn snap;
    static FILE *lg;
    static int budget = 200; /* log lines */
    if (drag_now_ms() - at < PHR_POLL_MS)
        return;
    at = drag_now_ms();
    int on = pm_count_on();
    if (on && !snap)
        *(void **) &snap = dlsym(RTLD_DEFAULT, "azstem_deck_snapshot");
    for (int d = 0; d < AZMOD_STEM_DECKS; d++) {
        struct azstem_deck_snap s;
        memset(&s, 0, sizeof s);
        s.size = (int) sizeof s;
        int known = on && snap && snap(d, &s) == 0;
        sm_lock();
        int st = g_phr[d].st;
        int same = known && s.content_id == g_phr[d].cid && !strcmp(s.title, g_phr[d].title);
        sm_unlock();
        if (!known || s.loaded == 0 || !s.content_id || !s.title[0]) {
            if (st && (!on || s.loaded == 0))
                phr_set(d, 0, "", 0, 0);
            continue;
        }
        if (s.loaded != 1 || (same && st))
            continue;
        if (st)
            phr_set(d, 0, "", 0, 0); /* another track: the old marks go at once */
        if (!lg && budget > 0) {
            lg = azlog_open("/tmp/azmod-phrase.log", "a");
            if (lg)
                setvbuf(lg, NULL, _IOLBF, 0);
        }
        struct phr_track t = {0};
        int ok = phr_resolve(s.content_id, s.title, &t, budget-- > 0 ? lg : 0);
        phr_set(d, s.content_id, s.title, ok ? 2 : 3, ok ? &t : 0);
    }
}
/* message thread: which of deck d's ruler downbeats are a bar 1 (phr_mask), 0 = none known */
static unsigned phr_marks(int d, double ms, double phase) {
    unsigned m = 0;
    if (d < 0 || d >= AZMOD_STEM_DECKS)
        return 0;
    sm_lock();
    if (g_phr[d].st == 2)
        m = phr_mask(&g_phr[d].t, ms, phase);
    sm_unlock();
    return m;
}
/* message thread: deck d's bar and beat (phr_count), 0 = unknown */
static unsigned phr_bar(int d, double ms, double phase) {
    unsigned n = 0;
    if (d < 0 || d >= AZMOD_STEM_DECKS)
        return 0;
    sm_lock();
    if (g_phr[d].st == 2)
        n = phr_count(&g_phr[d].t, ms, phase);
    sm_unlock();
    return n;
}
