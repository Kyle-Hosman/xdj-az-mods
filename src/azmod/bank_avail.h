/* SPDX-License-Identifier: GPL-3.0-only */
/* bank_avail.h: which banks of a Mod Menu bank row (Drum Roll, Sampler) can be picked. Kept
 * apart so the unit tests run this exact text (menu_list.c, menu_full.c, menu_input.c and
 * mod_menu_overlay.c / sampler_pads.c use it).
 *
 * azstem reports a bitmask of the banks on the stick that hold a sample it would load (bit 0 =
 * Bank 1). A bank outside it is MISSING: drawn grayed, and a tap or the knob never selects it.
 * The selected bank stays selected when it goes missing (shown grayed), so a stick swap never
 * changes the setting by itself. Without azstem's answer nothing is missing (no graying). */
#ifndef AZMOD_BANK_AVAIL_H
#define AZMOD_BANK_AVAIL_H

/* The missing-bank mask for `nbanks` banks: `known` = azstem answered, `avail` its bitmask. */
static inline unsigned bank_missing_mask(int known, unsigned avail, int nbanks) {
    if (!known || nbanks <= 0 || nbanks > 16)
        return 0u;
    return ~avail & ((1u << nbanks) - 1u);
}
static inline int bank_is_missing(unsigned missing, int b) {
    return b >= 0 && b < 16 && ((missing >> b) & 1u);
}
/* The bank a tap on bank b selects: b itself, or `cur` (no change) when b is missing. */
static inline int bank_tap(unsigned missing, int cur, int b) {
    return bank_is_missing(missing, b) ? cur : b;
}
/* The bank the knob steps to from `cur`: the next one that is not missing, wrapping; `cur`
 * itself when every other bank is missing. */
static inline int bank_step(unsigned missing, int n, int cur) {
    for (int k = 1; k < n; k++) {
        int b = (cur + k) % n;
        if (!bank_is_missing(missing, b))
            return b;
    }
    return cur;
}

#endif
