/* SPDX-License-Identifier: GPL-3.0-only */
/**
 * @file stream_sort.h
 * @brief Streaming playlist sort, the pure part: the order a streaming service's tracks are
 * shown in when the DJ sorts by BPM or key.
 *
 * Tracks without the value always end up last on screen, and tracks that tie keep the service's
 * own order, whichever way the list is sorted. Self-contained so the host tests compile it as is
 * (streamsort_test.c).
 */
#ifndef AZMOD_STREAM_SORT_H
#define AZMOD_STREAM_SORT_H

enum { /* EP147's SortKind */
    SS_KIND_DEFAULT = 0,
    SS_KIND_BPM = 4,
    SS_KIND_KEY = 12
};
#define SS_KEYS 24 /* key ids 1..24 = 1A, 1B, 2A ... 12B; anything else is no key */

struct ss_track {
    unsigned bpm100; /* BPM x 100, 0 = none */
    unsigned key;    /* key id, 0 = none */
};

/* what a track sorts by; 0 = it has no such value */
static inline unsigned ss_value(const struct ss_track *t, int kind) {
    if (kind == SS_KIND_BPM)
        return t->bpm100;
    if (kind == SS_KIND_KEY)
        return t->key <= SS_KEYS ? t->key : 0;
    return 0;
}
/* 1 when track a is shown after track b, for a that comes before b in the service's order */
static inline int ss_after(const struct ss_track *a, const struct ss_track *b, int kind, int desc) {
    unsigned x = ss_value(a, kind), y = ss_value(b, kind);
    if (!x || !y)
        return !x && y;
    return desc ? x < y : x > y;
}
/* out[row] = the service's position of the track shown on that row. tmp holds n entries. A stable
 * merge sort: a long playlist costs n log n, not n squared. 1 = the order differs from the
 * service's (0 for a kind this does not sort, or when no track has the value). */
static inline int ss_order(const struct ss_track *t, unsigned n, int kind, int desc, unsigned *out,
                           unsigned *tmp) {
    int moved = 0;
    for (unsigned i = 0; i < n; i++)
        out[i] = i;
    for (unsigned w = 1; w<n; w = w> n / 2 ? n : 2 * w) {
        for (unsigned lo = 0; lo < n;) {
            unsigned mid = n - lo > w ? lo + w : n, hi = n - mid > w ? mid + w : n;
            unsigned i = lo, j = mid;
            for (unsigned k = lo; k < hi; k++)
                tmp[k] = i < mid && (j >= hi || !ss_after(&t[out[i]], &t[out[j]], kind, desc))
                             ? out[i++]
                             : out[j++];
            lo = hi;
        }
        for (unsigned i = 0; i < n; i++)
            out[i] = tmp[i];
    }
    for (unsigned i = 0; i < n; i++)
        moved |= out[i] != i;
    return moved;
}
#endif
