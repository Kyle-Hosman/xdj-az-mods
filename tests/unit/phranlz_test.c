/* SPDX-License-Identifier: GPL-3.0-only */
/* The Phase Meter's 8-bar count (guest/azmod/phr_anlz.h), over files built here in the layout
 * rekordbox exports: the beat grid (PQTZ), malformed ones, which of the ruler's downbeats are
 * marked at a playhead position, and the bar and beat shown there.
 * PHRANLZ_HDR = the header under test. */
#include "check.h"
#include <stdlib.h>
#include <string.h>
#include PHRANLZ_HDR

static uint8_t buf[8192];
static size_t blen;
static void put16(size_t o, uint32_t v) {
    buf[o] = (uint8_t) (v >> 8);
    buf[o + 1] = (uint8_t) v;
}
static void put32(size_t o, uint32_t v) {
    put16(o, v >> 16);
    put16(o + 2, v & 0xffff);
}
static void file_start(void) {
    memset(buf, 0, sizeof buf);
    memcpy(buf, "PMAI", 4);
    put32(4, 28);
    blen = 28;
    memcpy(buf + blen, "PPTH", 4); /* another section first */
    put32(blen + 4, 16);
    put32(blen + 8, 20);
    blen += 20;
}
/* n beats from `first` ms, `step` apart, the first one beat `num` of its bar */
static size_t pqtz(uint32_t n, uint32_t first, uint32_t step, uint32_t num) {
    size_t o = blen;
    memcpy(buf + o, "PQTZ", 4);
    put32(o + 4, 24);
    put32(o + 8, 24 + 8 * n);
    put32(o + 20, n);
    for (uint32_t i = 0; i < n; i++) {
        put16(o + 24 + 8 * i, (i + num - 1) % 4 + 1);
        put16(o + 26 + 8 * i, 12000);
        put32(o + 28 + 8 * i, first + i * step);
    }
    blen += 24 + 8 * n;
    return o;
}
static int rd(void *ctx, uint8_t *b, size_t n, uint64_t off) {
    (void) ctx;
    if (off > blen || n > blen - off)
        return 0;
    memcpy(b, buf + off, n);
    return 1;
}
static int grid(struct phr_track *t) {
    memset(t, 0, sizeof *t);
    return phr_grid(rd, 0, blen, 1 << 20, t);
}
/* a grid of n beats at 500 ms from 100 ms */
static struct phr_track track(uint32_t n, uint32_t num) {
    struct phr_track t;
    file_start();
    pqtz(n, 100, 500, num);
    if (grid(&t) != 1)
        exit(2);
    return t;
}
/* the mask with the playhead `beats` after the track's first beat 1, the ruler agreeing */
static unsigned at(const struct phr_track *t, double beats) {
    return phr_mask(t, 100 + 500 * (beats + t->first), fmod(beats + 400, 4));
}
/* the count there, as bar * 10 + beat (0 = unknown) */
static unsigned bar_at(const struct phr_track *t, double beats) {
    unsigned n = phr_count(t, 100 + 500 * (beats + t->first), fmod(beats + 400, 4));
    return n ? (n - 1) / 4 * 10 + (n - 1) % 4 + 1 : 0;
}
/* every beat of the track from its first beat 1: 1.1 1.2 .. 8.4 1.1 .., and a mark on the
 * playhead's own bar exactly while the count is in bar 1; off = the playhead's error in beats */
static int counts(const struct phr_track *t, double off) {
    for (uint32_t i = 0; t->first + i < t->n; i++) {
        double b = i + 0.5 + off;
        if (bar_at(t, b) != (i / 4 % 8 + 1) * 10 + i % 4 + 1 || (at(t, b) >> 3 & 1) != (i / 4 % 8 == 0))
            return 0;
    }
    return 1;
}

int main(void) {
    ut_suite = "phrase marks";
    struct phr_track t;
    size_t o;
    double x;
    file_start();
    pqtz(200, 100, 500, 1);
    CHECK("the grid's beats and times",
          grid(&t) == 1 && t.n == 200 && t.first == 0 && t.ms[0] == 100 && t.ms[199] == 99600);
    free(t.ms);
    file_start();
    CHECK("a file without a grid", grid(&t) == 0 && !t.ms);
    file_start();
    o = pqtz(8, 0, 500, 1);
    put32(o + 20, 9);
    CHECK("a beat count past the section", grid(&t) == -1 && !t.ms);
    file_start();
    o = pqtz(8, 0, 500, 1);
    put32(o + 8, 24 + 8 * 8 + 1);
    CHECK("a section past the file", grid(&t) == -1 && !t.ms);
    file_start();
    o = pqtz(8, 0, 500, 1);
    put32(o + 28 + 8 * 5, 10);
    CHECK("a grid whose time runs back", grid(&t) == -1 && !t.ms);
    file_start();
    pqtz(1, 0, 500, 1);
    CHECK("one beat is no grid", grid(&t) == 0 && !t.ms);
    file_start();
    pqtz(3, 0, 500, 2);
    CHECK("a grid with no beat 1", grid(&t) == 0 && !t.ms);
    file_start();
    buf[0] = 'X';
    CHECK("not an analysis file", grid(&t) == -1);

    t = track(400, 1);
    CHECK("position inside the grid", phr_index(&t, 100 + 500 * 7.25, &x) && fabs(x - 7.25) < 1e-9);
    CHECK("position before the first beat", phr_index(&t, -400, &x) && fabs(x + 1) < 1e-9);
    CHECK("position past the last beat", phr_index(&t, 100 + 500 * 401.0, &x) && fabs(x - 401) < 1e-9);
    /* bits: 0 = 12 beats back, 3 = the playhead's own bar, 4 = the next bar, 5, 6 */
    CHECK("the track's first beat 1 is marked", at(&t, 0) == 1u << 3);
    CHECK("every eighth bar is marked", at(&t, 32) == 1u << 3 && at(&t, 64) == 1u << 3 && at(&t, 320) == 1u << 3);
    CHECK("later in that bar", at(&t, 34.6) == 1u << 3);
    CHECK("one, two and three bars ahead", at(&t, 30) == 1u << 4 && at(&t, 25) == 1u << 5 && at(&t, 21) == 1u << 6);
    CHECK("three bars back", at(&t, 45) == 1u);
    CHECK("halfway: no mark near", at(&t, 48) == 0);
    CHECK("before the track's start", at(&t, -2) == 1u << 4);
    CHECK("the count starts at 1.1", bar_at(&t, 0) == 11);
    CHECK("1.2 1.3 1.4 2.1", bar_at(&t, 1.2) == 12 && bar_at(&t, 2.5) == 13 && bar_at(&t, 3.9) == 14 && bar_at(&t, 4) == 21);
    CHECK("8.4, then 1.1", bar_at(&t, 31.5) == 84 && bar_at(&t, 32) == 11);
    CHECK("no count before the first beat 1", bar_at(&t, -2) == 0);
    CHECK("the whole track counts without a slip", counts(&t, 0));
    CHECK("and with the playhead a little early or late", counts(&t, 0.44) && counts(&t, -0.44));
    /* the ruler and the grid disagree by a little around a bar line: the ruler's bar counts */
    CHECK("just before the bar line", phr_mask(&t, 100 + 500 * 31.98, 0.01) == 1u << 3 &&
                                          phr_count(&t, 100 + 500 * 31.98, 0.01) == 5);
    CHECK("just after the bar line", phr_mask(&t, 100 + 500 * 32.02, 3.99) == 1u << 4 &&
                                         phr_count(&t, 100 + 500 * 31.9, 3.9) == 36);
    CHECK("parked a few ms before a beat: on it",
          bar_at(&t, -0.02) == 11 && bar_at(&t, 31.98) == 11 && bar_at(&t, 4.97) == 22 && bar_at(&t, 35.98) == 21);
    CHECK("and not from further away", bar_at(&t, -0.06) == 0 && bar_at(&t, 31.94) == 84 && bar_at(&t, 4.94) == 21);
    CHECK("a ruler one beat off the grid counts the same bar",
          phr_count(&t, 100 + 500 * 33.5, 0.5) == 5 && phr_count(&t, 100 + 500 * 31.5, 0.5) == 5);
    CHECK("a phase outside the bar is refused", phr_count(&t, 1000, 4) == 0 && phr_count(&t, 1000, -0.1) == 0);
    free(t.ms);
    for (uint32_t num = 2; num <= 4; num++) { /* a pickup: the grid starts inside a bar */
        char name[64];
        t = track(300, num);
        snprintf(name, sizeof name, "a grid that starts on beat %u", num);
        CHECK(name, t.first == 5 - num && counts(&t, 0) && bar_at(&t, -0.5) == 0 && at(&t, 0) == 1u << 3);
        free(t.ms);
    }
    { /* a grid that changes tempo: the beats count, not the milliseconds */
        file_start();
        o = pqtz(100, 0, 500, 1);
        for (uint32_t i = 40; i < 100; i++)
            put32(o + 28 + 8 * i, 20000 + (i - 40) * 400);
        grid(&t);
        CHECK("across a tempo change", phr_mask(&t, 19500, 3) == 1u << 2 && phr_count(&t, 20000 + 24 * 400, 0) == 5 &&
                                           phr_count(&t, 20000 + 23.5 * 400, 3.5) == 36);
        free(t.ms);
    }
    memset(&t, 0, sizeof t);
    CHECK("no track, no marks", phr_mask(&t, 1000, 0) == 0 && phr_count(&t, 1000, 0) == 0);
    return ut_summary();
}
