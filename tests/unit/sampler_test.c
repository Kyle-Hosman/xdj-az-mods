/* SPDX-License-Identifier: GPL-3.0-only */
/* The Sampler's audio side (guest/azstem/sampler.c, #included whole after drumroll.c by run.sh
 * through SMP_INC and DRUM_INC, so the suite runs the production text):
 *
 *   names    a file is a pad only by its exact base name pad1 .. pad8 (any letter case, .wav or
 *            .ogg): pad10, xpad1, pad1 copy, dot files and other extensions are not pads
 *   bank     SAMPLER/Bank N discovery (folder names in any letter case), which file a pad gets
 *            (a .wav before an .ogg), a missing bank swapped in empty, the stick going away
 *   voices   a press plays its pad from the top; a second press restarts it (the old hit fades);
 *            different pads overlap and add; decks are independent; a finished pad stops
 *   level    the gain rule, what is measured, and the peak's cap on the volume
 *   off      turning the Sampler off frees the samples, and presses made while it was off never
 *            fire when it comes back on
 *   swap     a bank is never freed while an audio block is inside the mix
 *   threads  the flusher swapping banks while the audio thread mixes and the bus thread presses
 *            pads (run under TSan in the sanitizer pass)
 *
 * argv[1]: scratch directory. */
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "check.h"

/* ---- what drumroll.c and sampler.c use from the rest of azstem ---- */
#define NDECK 4
#define EP_2754518 0x2754518
#define EP_2798328 0x2798328
#define EP_22043f0 0
static _Atomic(void *) g_ls_self[NDECK];
static _Atomic unsigned g_deck_trackgen[NDECK];
static uintptr_t ls_enter(int deck) { return (uintptr_t) atomic_load(&g_ls_self[deck]); }
static void ls_leave(int deck) { (void) deck; }
static void logln(const char *fmt, ...) {
    if (!getenv("UT_VERBOSE"))
        return;
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}
static int is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
#define dev_input_open(path) ((FILE *) NULL)
#define dev_flag(path) 0
static double eq_knob_gain(int v) {
    (void) v;
    return 1.0;
}
/* The Ogg decoder stands in with a fixed length, so a test can tell an .ogg pick from a .wav. */
#define OGG_FRAMES 4242
static float *decode_ogg_stereo_44100(const char *path, long *out_frames, long max_frames) {
    (void) path;
    (void) max_frames;
    float *b = calloc((size_t) OGG_FRAMES * 2, sizeof(float));
    for (long i = 0; b && i < OGG_FRAMES * 2; i++)
        b[i] = 0.125f;
    *out_frames = b ? OGG_FRAMES : 0;
    return b;
}
void azstem_drum_gate(int side, int on);
void azstem_drum_select(int side, int slot);
void azstem_drum_rate(int side, int idx);
void azstem_drum_touch(int side, int on);
void azstem_drum_bpm(int side, float bpm);
/* free() as the sources call it: records the Sampler's in-flight audio block count at the
 * moment a watched pointer is released. */
static void *ut_watch;
static int ut_watch_freed, ut_watch_inflight = -1;
static void ut_free(void *p);
#define free(p) ut_free(p)
/* nanosleep() as smp_rt_quiesce calls it: counted, so the swap test's fake audio block can tell
 * that the swap is waiting for it. */
static _Atomic long ut_sleeps;
static int ut_nanosleep(const struct timespec *a, struct timespec *b);
#define nanosleep(a, b) ut_nanosleep(a, b)
#include DRUM_INC
#include SMP_INC
#undef nanosleep
static int ut_nanosleep(const struct timespec *a, struct timespec *b) {
    atomic_fetch_add(&ut_sleeps, 1);
    return nanosleep(a, b);
}
#undef free
static void ut_free(void *p) {
    if (p && p == ut_watch) {
        __atomic_store_n(&ut_watch_freed, 1, __ATOMIC_SEQ_CST);
        ut_watch_inflight = atomic_load(&g_smp_rt_inflight);
    }
    free(p);
}

/* ---- the stick ---- */
static const char *dir;
static char stick[1100], base[1200];
static void sh(const char *fmt, ...) {
    char cmd[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    if (system(cmd) != 0)
        printf("      (command failed: %s)\n", cmd);
}
static void le16(FILE *f, unsigned v) {
    fputc(v & 255, f);
    fputc((v >> 8) & 255, f);
}
static void le32(FILE *f, unsigned v) {
    le16(f, v & 0xffff);
    le16(f, v >> 16);
}
/* A 16-bit mono 44100 Hz WAV of `frames` frames, every sample `level` (a pad's fingerprint). */
static void write_wav(const char *bank, const char *name, long frames, int level) {
    char p[1600];
    snprintf(p, sizeof p, "%s/%s/%s", base, bank, name);
    FILE *f = fopen(p, "wb");
    if (!f)
        return;
    unsigned dlen = (unsigned) frames * 2;
    fwrite("RIFF", 1, 4, f);
    le32(f, 4 + 8 + 16 + 8 + dlen);
    fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f);
    le32(f, 16);
    le16(f, 1);
    le16(f, 1);
    le32(f, 44100);
    le32(f, 88200);
    le16(f, 2);
    le16(f, 16);
    fwrite("data", 1, 4, f);
    le32(f, dlen);
    for (long i = 0; i < frames; i++)
        le16(f, (unsigned) level & 0xffff);
    fclose(f);
}
static void make_stick(void) {
    sh("rm -rf '%s'", stick);
    sh("mkdir -p '%s/Bank 1' '%s/BANK 2' '%s/Bank 1/sub'", base, base, base);
    write_wav("Bank 1", "pad1.wav", 1100, 1000);
    write_wav("Bank 1", "PAD3.WAV", 1300, 3000);
    write_wav("Bank 1", "pad6.wav", 1600, 6000);
    write_wav("Bank 1", "pad6.ogg", 10, 1); /* the .wav wins */
    write_wav("Bank 1", "pad10.wav", 999, 7);
    write_wav("Bank 1", "xpad2.wav", 999, 7);
    write_wav("Bank 1", "pad2 copy.wav", 999, 7);
    write_wav("Bank 1", "._pad4.wav", 999, 7);
    write_wav("Bank 1", ".pad4.wav", 999, 7);
    write_wav("Bank 1", "pad7.mp3", 999, 7);
    write_wav("Bank 1", "pad8.wav.part", 999, 7);
    sh("cp '%s/Bank 1/pad1.wav' '%s/Bank 1/sub/pad4.wav'", base, base); /* not in the bank itself */
    sh("touch '%s/Bank 1/pad5.ogg'", base);                             /* the stand-in decodes it */
    write_wav("BANK 2", "Pad2.wav", 2200, 2000);
    /* Bank 4: nothing the loader takes (a name that is not a pad, a dot file, not audio) */
    sh("mkdir -p '%s/Bank 4'", base);
    write_wav("Bank 4", "pad9.wav", 999, 7);
    write_wav("Bank 4", "._pad1.wav", 999, 7);
    sh("touch '%s/Bank 4/pad1.txt'", base);
}
/* Another stick at the same path: Bank 1 empty (its folder only), Bank 3 with pad 2. */
static void make_other_stick(void) {
    sh("mkdir -p '%s/Bank 1' '%s/Bank 3'", base, base);
    write_wav("Bank 3", "pad2.wav", 900, 900);
}
static int tick_until(int max, int (*cond)(void)) {
    for (int i = 0; i < max; i++) {
        sampler_service();
        if (cond())
            return i + 1;
    }
    return 0;
}
static int c_bank1(void) { return atomic_load(&g_smp_mask) == 0x35u && g_smp_bank == 1; }
static int c_bank2(void) { return g_smp_bank == 2; }
static int c_bank3(void) { return g_smp_bank == 3; }
static int c_off(void) { return g_smp_bank == 0; }
static int c_gone(void) { return azstem_sampler_available() == 0; }
static int c_never(void) { return 0; }
static int c_mask4(void) { return azstem_sampler_available() == 4; }
static int c_empty1(void) { return g_smp_bank == 1 && atomic_load(&g_smp_mask) == 0; }

static void test_names(void) {
    ut_suite = "sampler names";
    static const struct {
        const char *n;
        int pad;
    } cases[] = {
        {"pad1.wav", 0},
        {"pad8.ogg", 7},
        {"PAD3.WAV", 2},
        {"Pad5.Ogg", 4},
        {"pad10.wav", -1},
        {"pad0.wav", -1},
        {"pad9.wav", -1},
        {"xpad1.wav", -1},
        {"pad1x.wav", -1},
        {"pad1 copy.wav", -1},
        {"pad1.wav.part", -1},
        {"pad1.mp3", -1},
        {"pad1", -1},
        {"pad1.", -1},
        {".pad1.wav", -1},
        {"._pad1.wav", -1},
        {"pad.wav", -1},
        {"p1.wav", -1},
        {"pad1.backup.wav", -1},
        {"kick.wav", -1},
        {"", -1},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char what[160];
        snprintf(what, sizeof what, "'%s' -> %d", cases[i].n, cases[i].pad);
        CHECK(what, smp_pad_for_name(cases[i].n) == cases[i].pad);
    }
    CHECK("NULL is no pad", smp_pad_for_name(NULL) == -1);
}

static void test_bank(void) {
    ut_suite = "sampler bank";
    snprintf(stick, sizeof stick, "%s/stick", dir);
    snprintf(base, sizeof base, "%s/Sampler", stick);
    make_stick();
    setenv("AZSTEM_SAMPLER_DIR", base, 1);
    CHECK("off: the stick is scanned, nothing is loaded",
          tick_until(3, c_never) == 0 && azstem_sampler_available() == 3 && g_smp_bank == 0 &&
              atomic_load(&g_smp_loaded) == 0);
    CHECK("a bank folder with no pad file is not a bank (Bank 4: mask 0x3)",
          azstem_sampler_available() == 3);
    azstem_sampler_bank(1);
    CHECK("on with Bank 1: loads pad1, pad3, pad5 (.ogg) and pad6, nothing else",
          tick_until(3, c_bank1) > 0);
    CHECK("pad1 is pad1.wav", g_smp_smp[0].frames == 1100);
    CHECK("PAD3.WAV is pad3", g_smp_smp[2].frames == 1300);
    CHECK("pad5.ogg is pad5", g_smp_smp[4].frames == OGG_FRAMES);
    CHECK("pad6: the .wav, not the .ogg", g_smp_smp[5].frames == 1600);
    CHECK("pad10, xpad2, 'pad2 copy', dot files, .mp3, .part and subfolders load nothing",
          !g_smp_smp[1].data && !g_smp_smp[3].data && !g_smp_smp[6].data && !g_smp_smp[7].data);
    CHECK("state: loaded bits", (azstem_sampler_state(0) & 0xFFu) == 0x35u);
    azstem_sampler_bank(2);
    CHECK("Bank 2 found as 'BANK 2'", tick_until(3, c_bank2) > 0 && g_smp_smp[1].frames == 2200 &&
                                          atomic_load(&g_smp_mask) == 0x02u);
    azstem_sampler_bank(3);
    CHECK("a bank not on the stick is swapped in empty (its pads dark, not the old bank's)",
          tick_until(3, c_bank3) > 0 && atomic_load(&g_smp_mask) == 0 &&
              atomic_load(&g_smp_loaded) == 1);
    azstem_sampler_bank(1);
    tick_until(3, c_bank1);
    sh("mkdir -p '%s/Bank 3'", base);
    write_wav("Bank 3", "pad1.wav", 500, 500);
    CHECK("a bank written while the stick stays in: not reported yet",
          tick_until(10, c_never) == 0 && azstem_sampler_available() == 3);
    azstem_sampler_bank(1);
    CHECK("...reported when a bank is loaded", tick_until(3, c_bank1) >= 0 &&
                                                   azstem_sampler_available() == 7);
    sh("rm -rf '%s/Bank 3'", base);
    azstem_sampler_bank(1);
    tick_until(3, c_bank1);
    sh("mv '%s' '%s.gone'", stick, stick);
    CHECK("stick removed: no banks reported", tick_until(10, c_gone) > 0);
    CHECK("...and the loaded bank keeps playing from memory", g_smp_bank == 1 && g_smp_smp[0].data);
    sh("mv '%s.gone' '%s'", stick, stick);
    CHECK("stick back: found again and Bank 1 reloaded",
          tick_until(40, c_never) == 0 && azstem_sampler_available() == 3 && c_bank1());
    sh("mv '%s' '%s.first'", stick, stick);
    make_other_stick();
    CHECK("another stick swapped in: its banks reported (Bank 3 only)", tick_until(40, c_mask4) > 0);
    CHECK("...and the selected Bank 1, empty there, is loaded empty", tick_until(5, c_empty1) > 0);
    sh("rm -rf '%s'; mv '%s.first' '%s'", stick, stick, stick);
    CHECK("the first stick back: Banks 1 and 2, Bank 1 reloaded",
          tick_until(40, c_never) == 0 && azstem_sampler_available() == 3 && c_bank1());
}

/* ---- the mix ---- */
#define NS 256
static float out_l[NS], out_r[NS];
static float mix(int deck) {
    memset(out_l, 0, sizeof out_l);
    memset(out_r, 0, sizeof out_r);
    float *ch[2] = {out_l, out_r};
    smp_mix_block(deck, ch, 2, NS);
    float pk = 0.f;
    for (int i = 0; i < NS; i++)
        if (fabsf(out_l[i]) > pk)
            pk = fabsf(out_l[i]);
    return pk;
}
static unsigned playing(int deck) { return azstem_sampler_state(deck) >> 8; }

static void test_voices(void) {
    ut_suite = "sampler voices";
    /* Bank 1 is loaded by test_bank: pad1 1100 frames at 1000/32768, pad3 1300 at 3000/32768. */
    CHECK("setup: Bank 1 loaded", c_bank1() && atomic_load(&g_smp_loaded) == 1);
    CHECK("no press: silence", mix(0) == 0.f && playing(0) == 0);
    azstem_sampler_pad(0, 0);
    float pk = mix(0);
    const float one = 1000.f / 32768.f * g_smp_gain[0].lvl; /* pad1 at 100 % */
    CHECK("pad1 pressed: it sounds on deck 1", fabsf(pk - one) < 1e-6f && playing(0) == 0x01u);
    CHECK("...from the top, with a short fade-in", out_l[0] > 0.f && out_l[0] < out_l[SMP_FADE_IN]);
    CHECK("...and only on deck 1", mix(1) == 0.f && playing(1) == 0);
    mix(0);
    mix(0);
    CHECK("three blocks in: pad1 is at 3 blocks", g_smp_voice[0][0].pos == 3 * NS);
    azstem_sampler_pad(0, 0);
    azstem_sampler_pad(0, 0); /* two presses in one block restart it once */
    mix(0);
    CHECK("pressed again: pad1 restarts from the top", g_smp_voice[0][0].pos == NS);
    /* the new hit starts at 1/16 of its level; the cut one is still at full there */
    CHECK("...and the cut hit fades out instead of stopping dead", out_l[0] > 0.02f);
    CHECK("...over SMP_FADE_OUT frames (gone by the block's end)",
          g_smp_tail[0][0].pos == -1 && fabsf(out_l[NS - 1] - one) < 1e-4f);
    azstem_sampler_pad(0, 2);
    mix(0);
    CHECK("pad3 pressed while pad1 plays: both sound", playing(0) == 0x05u);

    /* overlap adds: pad1 alone, pad3 alone, then both, from a clean start each time */
    static float a[NS], b[NS];
    smp_reset_voices();
    azstem_sampler_pad(0, 0);
    mix(0);
    memcpy(a, out_l, sizeof a);
    smp_reset_voices();
    azstem_sampler_pad(0, 2);
    mix(0);
    memcpy(b, out_l, sizeof b);
    smp_reset_voices();
    azstem_sampler_pad(0, 0);
    azstem_sampler_pad(0, 2);
    mix(0);
    int add = 1;
    for (int i = 0; i < NS; i++)
        if (fabsf(out_l[i] - (a[i] + b[i])) > 1e-6f)
            add = 0;
    CHECK("two pads together are the sum of each alone", add);
    CHECK("a pad with no sample does nothing", (azstem_sampler_pad(0, 1), mix(0), playing(0) == 0x05u));
    int n = 0;
    while (playing(0) && n < 100) {
        mix(0);
        n++;
    }
    CHECK("finished pads stop by themselves", playing(0) == 0 && n > 0 && n < 10);
    azstem_sampler_pad(3, 5);
    CHECK("deck 4 plays its own pads", mix(3) > 0.f && playing(3) == 0x20u && playing(0) == 0);
    azstem_sampler_pad(7, 0);
    azstem_sampler_pad(0, 8);
    azstem_sampler_pad(-1, 0);
    CHECK("an unknown deck or pad is ignored", mix(0) == 0.f && playing(0) == 0);
    CHECK("an unknown deck reads as nothing", azstem_sampler_state(4) == 0 && azstem_sampler_state(-1) == 0);
}

static void test_off(void) {
    ut_suite = "sampler off";
    azstem_sampler_pad(0, 0);
    mix(0);
    azstem_sampler_bank(0);
    CHECK("turned off: the samples are freed", tick_until(3, c_off) > 0 && !g_smp_smp[0].data &&
                                                   atomic_load(&g_smp_mask) == 0 &&
                                                   atomic_load(&g_smp_loaded) == 0);
    CHECK("...and nothing sounds", mix(0) == 0.f && playing(0) == 0);
    azstem_sampler_pad(0, 0);
    azstem_sampler_pad(0, 2);
    CHECK("presses while off: nothing", mix(0) == 0.f);
    azstem_sampler_bank(1);
    CHECK("on again: Bank 1 reloaded", tick_until(3, c_bank1) > 0);
    CHECK("...and the presses made while off never fire", mix(0) == 0.f && playing(0) == 0);
}

/* ---- the volume: the files as they are at 100 %, and a change that does not click ---- */
static float prev_l; /* the last frame of the block before */
/* a block of deck `d`, and the largest step between two of its frames (the block before too) */
static float step_of(int d) {
    mix(d);
    float max = fabsf(out_l[0] - prev_l);
    for (int i = 1; i < NS; i++)
        if (fabsf(out_l[i] - out_l[i - 1]) > max)
            max = fabsf(out_l[i] - out_l[i - 1]);
    prev_l = out_l[NS - 1];
    return max;
}
static void test_volume(void) {
    ut_suite = "sampler volume";
    static const int pct[] = {100, 0, 5, 50, 150, 200};
    const float lvl = g_smp_gain[2].lvl, top = g_smp_gain[2].max;
    for (size_t k = 0; k < sizeof pct / sizeof pct[0]; k++) {
        for (int n = 0; n < 8; n++)
            mix(0); /* let the last hit end */
        azstem_sampler_volume(pct[k]);
        azstem_sampler_pad(0, 2);
        mix(0);
        const float *file = g_smp_smp[2].data;
        float g = (float) pct[k] / 100.f * lvl;
        if (g > top)
            g = top;
        int same = 1;
        for (int i = SMP_FADE_IN; i < NS; i++)
            same &= out_l[i] == file[2 * i] * g && out_r[i] == file[2 * i + 1] * g;
        char what[80];
        snprintf(what, sizeof what, "%d %%: the file's samples times %.2f, to the bit", pct[k], g);
        CHECK(what, same && file[2 * SMP_FADE_IN] != 0.f);
    }
    const float level = g_smp_smp[2].data[2 * SMP_FADE_IN] * lvl;
    /* the whole range in SMP_VOL_RAMP frames */
    const float most = level * SMP_VOL_TOP / (float) SMP_VOL_RAMP * 1.01f;
    for (int n = 0; n < 8; n++)
        mix(0);
    azstem_sampler_volume(100);
    azstem_sampler_pad(0, 2);
    mix(0);
    prev_l = out_l[NS - 1];
    azstem_sampler_volume(0);
    float a = step_of(0);
    CHECK("down under a sounding sample: no step above the ramp's, and it arrives",
          a > 0.f && a <= most && out_l[NS - 1] == 0.f);
    azstem_sampler_volume(200);
    float b = step_of(0), c = step_of(0);
    CHECK("up over the whole range, across a block edge: no step above the ramp's, and it arrives",
          b > 0.f && b <= most && c <= most && fabsf(out_l[NS - 1] - level * 2.f) < 1e-6f);
    for (int n = 0; n < 8; n++)
        mix(0);
    azstem_sampler_volume(-1);
    azstem_sampler_volume(201);
    azstem_sampler_pad(0, 2);
    mix(0);
    CHECK("a value out of range is ignored", fabsf(out_l[NS - 1] - level * 2.f) < 1e-6f);
    for (int n = 0; n < 8; n++)
        mix(0);
    azstem_sampler_volume(50);
    azstem_sampler_pad(1, 2);
    mix(1);
    CHECK("every deck: deck 2 plays at the volume set", fabsf(out_l[SMP_FADE_IN] - level * 0.5f) < 1e-6f);
    for (int n = 0; n < 8; n++)
        mix(1);
    azstem_sampler_volume(100);
}

/* ---- leveling: the rule, the measurement, and the peak's cap ---- */
static float lvl_buf[2 * 60000];
/* `frames` stereo frames of a square wave of amplitude `a`, from frame `at` */
static void square(long at, long frames, float a) {
    for (long i = at; i < at + frames; i++)
        lvl_buf[2 * i] = lvl_buf[2 * i + 1] = (i & 1) ? -a : a;
}
static double gain_db(long frames) {
    return 20.0 * log10((double) smp_level_gain(lvl_buf, frames).lvl);
}
static float db_amp(double db) { return (float) pow(10.0, db / 20.0); }
static int near(double a, double b) { return fabs(a - b) < 0.01; }

static void test_level_rule(void) {
    ut_suite = "sampler level rule";
    /* eight samples as measured on a real stick: loudness, peak, the loudness they end at */
    static const double t[8][3] = {
        {-25.8, -7.2, -19.1}, {-7.2, 0.5, -18.0}, {-10.6, -0.9, -18.0}, {-13.0, -3.9, -18.0}, {-10.6, -3.2, -18.0}, {-3.4, 0.0, -18.0}, {-18.8, -6.8, -18.0}, {-7.5, 1.6, -18.0}};
    for (int i = 0; i < 8; i++) {
        double out = t[i][0] + smp_level_db(t[i][0], t[i][1]);
        char what[80];
        snprintf(what, sizeof what, "pad %d: %.1f dBFS ends at %.1f", i + 1, t[i][0], t[i][2]);
        CHECK(what, fabs(out - t[i][2]) < 0.05 && t[i][1] + out - t[i][0] <= -0.5 + 1e-9);
    }

    memset(lvl_buf, 0, sizeof lvl_buf);
    square(0, 30000, db_amp(-6));
    CHECK("a loud sample is turned down to -18", near(gain_db(30000), -12.0));
    square(0, 30000, db_amp(-24));
    CHECK("a quiet one is turned up to -18", near(gain_db(30000), 6.0));
    square(0, 30000, db_amp(-40));
    CHECK("a very quiet one by 12 dB at most", near(gain_db(30000), 12.0));
    square(0, 30000, db_amp(-24));
    lvl_buf[2 * 100 + 1] = db_amp(-2); /* one peak, right channel only */
    CHECK("a peak stops the boost at -0.5 dBFS", fabs(gain_db(30000) - 1.5) < 0.01);
    CHECK("...and the volume's top at the same peak",
          near(20.0 * log10((double) smp_level_gain(lvl_buf, 30000).max), 1.5));
    square(0, 30000, 1.2f);
    CHECK("a peak above 0 dBFS comes down", near(gain_db(30000), -18.0 - 20.0 * log10(1.2)));
    memset(lvl_buf, 0, sizeof lvl_buf);
    smp_gain q = smp_level_gain(lvl_buf, 30000);
    CHECK("a silent file is left alone, at any volume", q.lvl == 1.f && q.max == SMP_VOL_TOP);
    CHECK("...and so is an empty one", smp_level_gain(lvl_buf, 0).lvl == 1.f);
    square(0, 3, db_amp(-6));
    CHECK("a very short sample is measured whole", near(gain_db(3), -12.0));
    memset(lvl_buf, 0, sizeof lvl_buf);
    square(20000, 1000, db_amp(-6));
    CHECK("silence before and after a sound is not measured", near(gain_db(60000), -12.0));
    square(0, 60000, db_amp(-30));
    square(30000, SMP_LVL_WINDOW, db_amp(-6));
    CHECK("the loudest 400 ms decide, not the average", near(gain_db(60000), -12.0));
}

static void test_level(void) {
    ut_suite = "sampler level";
    for (int n = 0; n < 8; n++)
        mix(0);
    /* Bank 1 pad3: 1300 frames at 3000/32768 (-20.8 dBFS), so it is turned up */
    const float *file = g_smp_smp[2].data;
    const float level = file[2 * SMP_FADE_IN];
    const smp_gain got = g_smp_gain[2];
    CHECK("the bank's gain is measured at load",
          near(20.0 * log10((double) got.lvl), -18.0 - 20.0 * log10((double) level)) &&
              near(20.0 * log10((double) got.max), -0.5 - 20.0 * log10((double) level)));
    /* a pad whose peak allows less than the slider's top */
    g_smp_gain[2].lvl = 1.2f;
    g_smp_gain[2].max = 1.5f;
    azstem_sampler_volume(100);
    azstem_sampler_pad(0, 2);
    mix(0);
    CHECK("100 %: the sample at its gain", fabsf(out_l[NS - 1] - level * 1.2f) < 1e-6f);
    const float most = level * 1.2f * SMP_VOL_TOP / (float) SMP_VOL_RAMP * 1.01f;
    prev_l = out_l[NS - 1];
    azstem_sampler_volume(200);
    float a = step_of(0), b = step_of(0);
    CHECK("200 %: stops at the most the peak allows, with no step above the ramp's",
          a > 0.f && a <= most && b == 0.f && out_l[NS - 1] == level * 1.5f);
    azstem_sampler_volume(50);
    float c = step_of(0);
    CHECK("down again from the cap: no step above the ramp's",
          c > 0.f && c <= most && fabsf(out_l[NS - 1] - level * 0.6f) < 1e-6f);
    for (int n = 0; n < 8; n++)
        mix(0);
    g_smp_gain[2] = got;
    azstem_sampler_volume(100);
}

/* ---- the swap: never free under the audio thread (as drumroll_test's drum swap) ---- */
enum {
    HOLD_UNTIL_WAIT,
    HOLD_UNTIL_DONE
};
static _Atomic int hold_mode, holding, swap_done;
static _Atomic long hold_sleeps0;
static long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}
static void *fake_audio_block(void *arg) {
    (void) arg;
    atomic_fetch_add(&g_smp_rt_inflight, 1); /* inside smp_mix_block */
    atomic_store(&hold_sleeps0, atomic_load(&ut_sleeps));
    atomic_store(&holding, 1);
    long t_end = now_ms() + 10000;
    while (now_ms() < t_end) {
        if (atomic_load(&hold_mode) == HOLD_UNTIL_WAIT
                ? __atomic_load_n(&ut_watch_freed, __ATOMIC_SEQ_CST) ||
                      atomic_load(&ut_sleeps) != atomic_load(&hold_sleeps0)
                : atomic_load(&swap_done))
            break;
        struct timespec ts = {0, 100000};
        nanosleep(&ts, NULL);
    }
    atomic_fetch_sub(&g_smp_rt_inflight, 1);
    return NULL;
}
static void test_swap(void) {
    ut_suite = "sampler swap";
    void *old = g_smp_smp[0].data;
    CHECK("setup: Bank 1 loaded", old != NULL && atomic_load(&g_smp_loaded) == 1);
    ut_watch = old;
    ut_watch_freed = 0;
    ut_watch_inflight = -1;
    atomic_store(&hold_mode, HOLD_UNTIL_WAIT);
    atomic_store(&holding, 0);
    atomic_store(&swap_done, 0);
    pthread_t th;
    pthread_create(&th, NULL, fake_audio_block, NULL);
    while (!atomic_load(&holding));
    smp_load_bank(2);
    atomic_store(&swap_done, 1);
    pthread_join(th, NULL);
    CHECK("the replaced bank is freed", ut_watch_freed == 1);
    CHECK("...only after the audio block left the mix", ut_watch_inflight == 0);
    CHECK("Bank 2 is active", g_smp_bank == 2 && g_smp_smp[1].frames == 2200);

    void *cur = g_smp_smp[1].data;
    ut_watch = cur;
    ut_watch_freed = 0;
    atomic_store(&hold_mode, HOLD_UNTIL_DONE);
    atomic_store(&holding, 0);
    atomic_store(&swap_done, 0);
    pthread_create(&th, NULL, fake_audio_block, NULL);
    while (!atomic_load(&holding));
    smp_load_bank(1);
    atomic_store(&swap_done, 1);
    pthread_join(th, NULL);
    CHECK("a swap that cannot quiesce frees nothing in use", ut_watch_freed == 0);
    CHECK("...keeps the loaded bank, reopens the gate and asks again",
          g_smp_bank == 2 && g_smp_smp[1].data == cur && atomic_load(&g_smp_loaded) == 1 &&
              atomic_load(&g_smp_want_bank) == 1);
    ut_watch = NULL;
    CHECK("...and the retry succeeds once the audio thread is out", tick_until(3, c_bank1) > 0);
}

/* ---- three threads: flusher swaps, audio mixes, bus presses ---- */
static _Atomic int stop_threads;
static _Atomic long rt_blocks, bus_presses;
static void *rt_thread(void *arg) {
    (void) arg;
    static float l[64], r[64];
    float *ch[2] = {l, r};
    while (!atomic_load(&stop_threads)) {
        for (int d = 0; d < SMP_DECKS; d++) {
            memset(l, 0, sizeof l);
            memset(r, 0, sizeof r);
            smp_mix_block(d, ch, 2, 64);
            atomic_fetch_add(&rt_blocks, 1);
        }
        struct timespec ts = {0, 300000}; /* the audio thread is idle between blocks */
        nanosleep(&ts, NULL);
    }
    return NULL;
}
static void *bus_thread(void *arg) {
    (void) arg;
    unsigned x = 12345;
    while (!atomic_load(&stop_threads)) {
        x = x * 1103515245u + 12345u;
        azstem_sampler_pad((int) ((x >> 8) % SMP_DECKS), (int) ((x >> 16) % SMP_PADS));
        (void) azstem_sampler_state((int) ((x >> 4) % SMP_DECKS));
        azstem_sampler_volume(5 * (int) ((x >> 24) % 41));
        atomic_fetch_add(&bus_presses, 1);
        struct timespec ts = {0, 50000};
        nanosleep(&ts, NULL);
    }
    return NULL;
}
static void test_threads(void) {
    ut_suite = "sampler threads";
    pthread_t rt, bus;
    atomic_store(&stop_threads, 0);
    pthread_create(&rt, NULL, rt_thread, NULL);
    pthread_create(&bus, NULL, bus_thread, NULL);
    int swaps = 0;
    /* at least 24 swaps, and on until both other threads have really run beside them (a loaded
     * machine can start them late) */
    for (int i = 0; i < 2000 && (i < 24 || atomic_load(&rt_blocks) <= 100 ||
                                 atomic_load(&bus_presses) <= 100);
         i++) {
        azstem_sampler_bank(i % 6 == 5 ? 0 : 1 + i % 2);
        for (int k = 0; k < 3; k++)
            sampler_service();
        swaps++;
        struct timespec ts = {0, 2000000};
        nanosleep(&ts, NULL);
    }
    atomic_store(&stop_threads, 1);
    pthread_join(rt, NULL);
    pthread_join(bus, NULL);
    CHECK("the three threads ran together (blocks, presses, swaps)",
          atomic_load(&rt_blocks) > 100 && atomic_load(&bus_presses) > 100 && swaps >= 24);
    azstem_sampler_bank(2);
    CHECK("afterwards the state is whole: Bank 2 loaded", tick_until(3, c_bank2) > 0 &&
                                                              atomic_load(&g_smp_mask) == 0x02u);
}

int main(int argc, char **argv) {
    dir = argc > 1 ? argv[1] : "/tmp";
    test_names();
    test_bank();
    test_voices();
    test_volume();
    test_level_rule();
    test_level();
    test_off();
    test_swap();
    test_threads();
    azstem_sampler_bank(0);
    tick_until(3, c_off); /* free the samples: the ASan pass checks for leaks */
    return ut_summary();
}
