// SPDX-License-Identifier: GPL-3.0-only
/* Is an EP147 view the one on screen? Read from JUCE's own component tree: EP147 leaves a
 * screen either by detaching its view, by hiding it, or by raising another view over it, so
 * the view's own visible flag alone does not answer it.
 *
 * juce::Component (1.30 and 2.00): parentComponent +0x18, bounds x y w h +0x20 (int32 each),
 * childComponentList.data +0x40 and .numUsed +0x50 (last child on top), flags +0xc0 (bit 0 =
 * has a window of its own, bit 1 = visible).
 *
 * Self-contained apart from ep_mem.h so the host tests compile it as is (viewtop_test.c). */
#ifndef AZMOD_VIEW_TOP_H
#define AZMOD_VIEW_TOP_H
#include "ep_mem.h"

/* 1 = `c` is visible up to its window and nothing visible lies over its point (x, y); 0 = it
 * is hidden, detached or covered there; -1 = something could not be read. *over = the view
 * that covers it (0 = none). Message thread only, `c` live for the call: parents and their
 * children are reached through JUCE's own fields of live components. */
static int view_on_top(uintptr_t c, int x, int y, uintptr_t *over) {
    *over = 0;
    for (int depth = 0; depth < 32; depth++) {
        uintptr_t flags, par, xy, kids, n;
        if (!own_q(c + 0xc0, &flags) || !own_q(c + 0x18, &par) || !own_q(c + 0x20, &xy))
            return -1;
        if (!(flags & 2))
            return 0;
        if (!par)
            return (int) (flags & 1); /* the top: a window, or detached */
        x += (int) (int32_t) (uint32_t) xy;
        y += (int) (int32_t) (uint32_t) (xy >> 32);
        if (!own_q(par + 0x40, &kids) || !own_q(par + 0x50, &n))
            return -1;
        int cnt = (int) (uint32_t) n, at = -1;
        if (cnt <= 0 || cnt > 256)
            return -1;
        for (int i = 0; i < cnt; i++) {
            uintptr_t k, f, kxy, kwh;
            if (!own_q(kids + 8 * (uintptr_t) i, &k))
                return -1;
            if (k == c) {
                at = i;
                continue;
            }
            if (at < 0 || !k)
                continue; /* under it */
            if (!own_q(k + 0xc0, &f) || !own_q(k + 0x20, &kxy) || !own_q(k + 0x28, &kwh))
                return -1;
            int kx = (int32_t) (uint32_t) kxy, ky = (int32_t) (uint32_t) (kxy >> 32);
            int kw = (int32_t) (uint32_t) kwh, kh = (int32_t) (uint32_t) (kwh >> 32);
            if ((f & 2) && x >= kx && y >= ky && x - kx < kw && y - ky < kh) {
                *over = k;
                return 0;
            }
        }
        if (at < 0)
            return -1;
        c = par;
    }
    return -1;
}
#endif
