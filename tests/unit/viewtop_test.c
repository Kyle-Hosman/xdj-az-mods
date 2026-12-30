/* SPDX-License-Identifier: GPL-3.0-only */
/* Is EP147's SOURCE view the screen in front (guest/azmod/view_top.h)? A stand-in component tree
 * with the three ways EP147 leaves a screen: the view hidden, detached, or another view raised
 * over it. A view under it, a hidden one over it or one beside the point must not count. run.sh
 * also builds this from mutated copies; each must fail. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include VIEWTOP_HDR
#include "check.h"

struct comp {
    uintptr_t vt, pad1[2], parent;
    int32_t x, y, w, h;
    uintptr_t pad2[2];
    struct comp **kids;
    int32_t alloc, pad3;
    int32_t used, pad4;
    uintptr_t pad5[13];
    uintptr_t flags;
};
_Static_assert(offsetof(struct comp, kids) == 0x40 && offsetof(struct comp, used) == 0x50 &&
                   offsetof(struct comp, flags) == 0xc0,
               "juce::Component as EP147 lays it out");

static struct comp root, stack, src, under, over;
static struct comp *root_kids[1] = {&stack}, *views[3] = {&under, &src, &over};
static uintptr_t by;
static void reset(void) {
    struct comp screen = {.w = 1280, .h = 800, .flags = 2};
    root = stack = src = under = over = screen;
    root.flags = 3, root.kids = root_kids, root.used = 1;
    stack.parent = (uintptr_t) &root, stack.kids = views, stack.used = 3;
    src.parent = under.parent = over.parent = (uintptr_t) &stack;
    over.flags = 0;
}
static int top(void) { return view_on_top((uintptr_t) &src, 102, 35, &by); }

int main(void) {
    ut_suite = "view top";
    reset();
    CHECK("shown, a visible view under it", top() == 1 && !by);
    over.flags = 2;
    CHECK("another view raised over it", top() == 0 && by == (uintptr_t) &over);
    over.x = 640, over.w = 640;
    CHECK("a pane beside the point", top() == 1);
    over.x = 0, over.w = 1280, over.y = 60;
    CHECK("a pane below the point", top() == 1);
    reset();
    src.flags = 0;
    CHECK("hidden", top() == 0);
    reset();
    stack.flags = 0;
    CHECK("a hidden parent", top() == 0);
    reset();
    src.parent = 0;
    CHECK("detached", top() == 0);
    reset();
    src.y = 40, over.flags = 2, over.h = 70; /* the point is at y 75 of the parent */
    CHECK("the point moves with the view's place", top() == 1);
    reset();
    stack.used = 1;
    CHECK("not among its parent's children: unknown", top() == -1);
    reset();
    stack.used = 100000;
    CHECK("an implausible child count: unknown", top() == -1);
    return ut_summary();
}
