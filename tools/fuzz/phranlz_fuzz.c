/* SPDX-License-Identifier: GPL-3.0-only */
/* A track's beat grid from its analysis file on the stick (guest/azmod/phr_anlz.h), read by the
 * Phase Meter's worker from any file a library row points at.
 *
 * The result is -1, 0 or 1; with 1 it has at least two beats, no more than the input holds, its
 * first beat 1 among them, and its time never runs back. The marks at any position and phase stay
 * inside the ruler's downbeats, and the count inside 1.1 to 8.4. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "fuzz_common.h"
#include PHRANLZ_HDR

struct fz_mem {
    const uint8_t *d;
    size_t n;
};
static int fz_read(void *ctx, uint8_t *b, size_t n, uint64_t off) {
    const struct fz_mem *m = (const struct fz_mem *) ctx;
    if (off > m->n || n > m->n - off)
        return 0;
    memcpy(b, m->d + off, n);
    return 1;
}
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n) {
    struct fz_mem m = {d, n};
    struct phr_track t;
    memset(&t, 0, sizeof t);
    int r = phr_grid(fz_read, &m, n, 1 << 24, &t);
    FZ_ASSERT(r >= -1 && r <= 1 && (r == 1) == (t.ms != 0));
    if (r != 1)
        return 0;
    FZ_ASSERT(t.n >= 2 && t.n <= PHR_MAX_BEATS && t.n <= n / 8 && t.first < t.n);
    for (uint32_t i = 1; i < t.n; i++)
        FZ_ASSERT(t.ms[i] >= t.ms[i - 1]);
    double ms = n >= 4 ? (double) (int32_t) phr_be32(d + n - 4) : 0;
    double ph = n ? (d[n - 1] & 63) / 16.0 : 0;
    FZ_ASSERT(phr_mask(&t, ms, ph) < 1u << 7);
    FZ_ASSERT(phr_mask(&t, (double) t.ms[t.n - 1] / 2, ph) < 1u << 7);
    unsigned c = phr_count(&t, ms, ph);
    FZ_ASSERT(c == 0 || (c >= 5 && c <= 4 * PHR_LEN + 4));
    free(t.ms);
    return 0;
}
