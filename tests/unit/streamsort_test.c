/* SPDX-License-Identifier: GPL-3.0-only */
/* The order of a sorted streaming playlist. STREAMSORT_HDR = the header under test. */
#include "check.h"
#include STREAMSORT_HDR
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ok(cond, name) CHECK(name, cond)
static int is(const struct ss_track *t, unsigned n, int kind, int desc, const unsigned *want) {
    unsigned out[16], tmp[16];
    ss_order(t, n, kind, desc, out, tmp);
    return !memcmp(out, want, n * sizeof *want);
}
int main(void) {
    ut_suite = "stream sort order";
    static const struct ss_track t[6] = {{12800, 9}, {0, 24}, {12600, 0}, {12800, 1}, {13000, 9}, {0, 25}};
    ok(is(t, 6, SS_KIND_BPM, 0, (unsigned[]) {2, 0, 3, 4, 1, 5}), "BPM up: ties as given, none last");
    ok(is(t, 6, SS_KIND_BPM, 1, (unsigned[]) {4, 0, 3, 2, 1, 5}), "BPM down: ties as given, none last");
    ok(is(t, 6, SS_KIND_KEY, 0, (unsigned[]) {3, 0, 4, 1, 2, 5}), "key up: 1A first, no key and bad id last");
    ok(is(t, 6, SS_KIND_KEY, 1, (unsigned[]) {1, 0, 4, 3, 2, 5}), "key down");
    ok(is(t, 6, SS_KIND_DEFAULT, 0, (unsigned[]) {0, 1, 2, 3, 4, 5}), "# keeps the service's order");
    ok(is(t, 6, 2, 1, (unsigned[]) {0, 1, 2, 3, 4, 5}), "another sort kind changes nothing");
    unsigned o[2], m[2];
    ok(!ss_order(t, 0, SS_KIND_BPM, 0, o, m), "empty list");
    ok(!ss_order(t, 1, SS_KIND_BPM, 0, o, m) && o[0] == 0, "one track");
    static const struct ss_track nokey[2] = {{12000, 0}, {11000, 0}};
    ok(!ss_order(nokey, 2, SS_KIND_KEY, 1, o, m), "no track has a key (TIDAL): unchanged");
    /* every length to 300: each track once, sorted, stable, none last */
    int bad = 0;
    srand(7);
    for (unsigned n = 0; n <= 300; n++)
        for (int v = 0; v < 4; v++) {
            struct ss_track *r = calloc(n + 1, sizeof *r);
            unsigned *out = calloc(n + 1, sizeof *out), *tmp = calloc(n + 1, sizeof *tmp);
            char *seen = calloc(n + 1, 1);
            int kind = v & 1 ? SS_KIND_KEY : SS_KIND_BPM, desc = v >> 1;
            for (unsigned i = 0; i < n; i++)
                r[i] = (struct ss_track) {rand() % 5 ? 9000 + 50 * (rand() % 40) : 0, rand() % 27};
            ss_order(r, n, kind, desc, out, tmp);
            for (unsigned i = 0; i < n; i++) {
                bad += out[i] >= n || seen[out[i]]++;
                if (i) {
                    unsigned a = ss_value(&r[out[i - 1]], kind), b = ss_value(&r[out[i]], kind);
                    bad += (!a && b) || (a && b && (desc ? a < b : a > b)) || (a == b && out[i - 1] > out[i]);
                }
            }
            free(r), free(out), free(tmp), free(seen);
        }
    ok(!bad, "1204 random lists: complete, sorted, stable, none last");
    return ut_summary();
}
