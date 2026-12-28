/* SPDX-License-Identifier: GPL-3.0-only */
/**
 * @file phr_anlz.h
 * @brief A track's beat grid from its rekordbox analysis file, and its count of 8-bar phrases,
 * for the Phase Meter (phrase_marks.c).
 *
 * The grid is section PQTZ of ANLZ0000.DAT, big-endian like every ANLZ section (tag, header
 * length 24, total length): u32 count at +0x14, then 8 bytes per beat: u16 beat in the bar (1..4),
 * u16 BPM x100, u32 time in ms. A grid can start inside a bar: its first beat 1 starts the count.
 *
 * Pure parsing of untrusted bytes: every length is checked against what is left, nothing reads
 * past the input, and a malformed section gives -1 (fuzzed by tools/fuzz phranlz).
 */
#ifndef AZMOD_PHR_ANLZ_H
#define AZMOD_PHR_ANLZ_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PHR_MAX_BEATS 65535u
#define PHR_GRID_HDR 24u

static inline uint32_t phr_be32(const uint8_t *p) {
    return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}
static inline uint32_t phr_be16(const uint8_t *p) {
    return (uint32_t) p[0] << 8 | p[1];
}

struct phr_track {
    uint32_t *ms;   /* n beats: each one's time (malloc'd) */
    uint32_t n;
    uint32_t first; /* the first beat 1: bar 1 of the count */
};

/* The first section `tag` of an ANLZ file of `size` bytes (at most max), at most cap bytes long,
 * reading only the section headers before it. rd(ctx, buf, n, off) reads n bytes at off, 1 when
 * all of them were read. 1 = found (*s to free, *len its length), 0 = no such section, -1 = the
 * file is malformed, unreadable or larger than max, or the section longer than cap. */
typedef int (*phr_read_fn)(void *ctx, uint8_t *buf, size_t n, uint64_t off);
static inline int phr_section(phr_read_fn rd, void *ctx, uint64_t size, uint64_t max,
                              const char tag[4], uint32_t cap, uint8_t **s, uint32_t *len) {
    uint8_t h[12];
    if (size < 12 || size > max || !rd(ctx, h, 12, 0) || memcmp(h, "PMAI", 4))
        return -1;
    uint64_t o = phr_be32(h + 4);
    if (o < 12 || o > size)
        return -1;
    while (size - o >= 12) {
        if (!rd(ctx, h, 12, o))
            return -1;
        uint32_t hl = phr_be32(h + 4), l = phr_be32(h + 8);
        if (l < 12 || l > size - o || hl < 12 || hl > l)
            return -1;
        if (!memcmp(h, tag, 4)) {
            if (l > cap)
                return -1;
            uint8_t *b = (uint8_t *) malloc(l);
            if (!b || !rd(ctx, b, l, o)) {
                free(b);
                return -1;
            }
            *s = b;
            *len = l;
            return 1;
        }
        o += l;
    }
    return size == o ? 0 : -1;
}
/* The beat grid of a .DAT into t. 1 = found (t->ms to free), 0 = no grid, fewer than two beats or
 * no beat 1 among them, -1 = malformed. */
static inline int phr_grid(phr_read_fn rd, void *ctx, uint64_t size, uint64_t max,
                           struct phr_track *t) {
    uint8_t *s = 0;
    uint32_t len = 0;
    int r = phr_section(rd, ctx, size, max, "PQTZ", PHR_GRID_HDR + 8 * PHR_MAX_BEATS, &s, &len);
    if (r != 1)
        return r;
    uint32_t n = len >= PHR_GRID_HDR ? phr_be32(s + 0x14) : 0;
    if (len < PHR_GRID_HDR || phr_be32(s + 4) != PHR_GRID_HDR || n > PHR_MAX_BEATS ||
        len != PHR_GRID_HDR + 8 * n) {
        free(s);
        return -1;
    }
    uint32_t first = 0;
    while (first < n && phr_be16(s + PHR_GRID_HDR + 8 * first) != 1)
        first++;
    if (n < 2 || first == n) {
        free(s);
        return 0;
    }
    uint32_t *ms = (uint32_t *) calloc(n, sizeof *ms);
    for (uint32_t i = 0; ms && i < n; i++) {
        ms[i] = phr_be32(s + PHR_GRID_HDR + 8 * i + 4);
        if (i && ms[i] < ms[i - 1]) { /* time never runs back */
            free(ms);
            ms = 0;
        }
    }
    free(s);
    if (!ms)
        return -1;
    t->ms = ms;
    t->n = n;
    t->first = first;
    return 1;
}
/* Where `ms` of track time falls in the grid, in beats from its first one (negative before it);
 * outside the grid its first or last beat's length goes on. 1 = known. */
static inline int phr_index(const struct phr_track *t, double ms, double *idx) {
    if (!t->ms || t->n < 2)
        return 0;
    uint32_t lo = 0, hi = t->n - 1; /* the beat pair [lo, lo + 1] around ms */
    while (hi - lo > 1) {
        uint32_t m = lo + (hi - lo) / 2;
        if ((double) t->ms[m] <= ms)
            lo = m;
        else
            hi = m;
    }
    double w = (double) t->ms[lo + 1] - (double) t->ms[lo];
    if (!(w > 0))
        return 0;
    *idx = lo + (ms - (double) t->ms[lo]) / w;
    return *idx > -1e6 && *idx < 1e6;
}
/* The bar whose first beat is grid beat b, counted as DJs count: 1 to PHR_LEN from the track's
 * first beat 1, then 1 again, to its end. 0 = before that beat. The nearest whole bar, so a ruler
 * that disagrees with the grid by a beat still counts the same bar. */
#define PHR_LEN 8
static inline int phr_bar_no(const struct phr_track *t, long b) {
    long n = lround((double) (b - (long) t->first) / 4);
    return n < 0 ? 0 : (int) (n % PHR_LEN) + 1;
}
/* The ruler's downbeats k = -12, -8 .. 12 beats from the bar the playhead is in: bit k / 4 + 3 set
 * on a bar 1 (phr_bar_no). ms = the playhead in track time, phase = its beat in the bar [0, 4) as
 * the ruler draws it, so the marks sit on the ruler's own downbeats. */
#define PHR_K 12
static inline unsigned phr_mask(const struct phr_track *t, double ms, double phase) {
    double idx;
    unsigned m = 0;
    if (!phr_index(t, ms, &idx))
        return 0;
    long bar = lround(idx - phase);
    for (int k = -PHR_K; k <= PHR_K; k += 4)
        if (phr_bar_no(t, bar + k) == 1)
            m |= 1u << (k / 4 + PHR_K / 4);
    return m;
}
/* The playhead's bar and beat, counted up: 4 * bar + beat, both from 1 (5 = bar 1 beat 1), 0 =
 * unknown. The bar is phr_mask's. A deck parked on a cue stands a few ms off its beat, before it
 * as often as after: less than PHR_EARLY of a beat before one counts as on it (the ruler's tick is
 * under the playhead line there). */
#define PHR_EARLY 0.05
static inline unsigned phr_count(const struct phr_track *t, double ms, double phase) {
    double idx;
    if (!(phase >= 0 && phase < 4) || !phr_index(t, ms, &idx))
        return 0;
    long bar = lround(idx - phase);
    phase += PHR_EARLY;
    if (phase >= 4) {
        phase -= 4;
        bar += 4;
    }
    int n = phr_bar_no(t, bar);
    return n ? 4 * (unsigned) n + (unsigned) phase + 1 : 0;
}
#endif
