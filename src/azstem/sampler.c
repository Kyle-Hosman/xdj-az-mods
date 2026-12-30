/* SPDX-License-Identifier: GPL-3.0-only */
/**
 * @file sampler.c
 * @brief The Sampler: eight one-shot sample pads per deck. Included from stem_playback.c,
 * after drumroll.c, whose loader it shares.
 *
 * `SAMPLER/Bank N/` on the stick holds pad1 .. pad8 (.wav or .ogg). With the Sampler on, the
 * KEY SHIFT pad page plays them: a press starts that pad's sample from the top (a second press
 * restarts it), and different pads overlap. Each deck has its own eight voices; the bank and
 * the volume are shared by every deck.
 *
 * File names are a wire format (the desktop app writes them): a file maps to a pad only by its
 * exact base name `padN`, N = 1..8, in any letter case, never by a substring, so `pad10`,
 * `xpad1` and `pad1 copy` are not pads. Folder names are matched in any letter case, like
 * DRUM ROLLS. Dot files are skipped.
 *
 * azmod owns input and calls the azstem_sampler_* exports; this file owns discovery,
 * decoding (drumroll.c's decoders), the voices and the mix.
 *
 * Threading: the mix runs on the audio thread (no allocation, syscalls or locks); discovery,
 * loading and freeing run on the flusher thread; a pad press arrives on azmod's bus thread as
 * one atomic increment. A bank is swapped or freed only after the audio thread has left the
 * mix (smp_rt_quiesce, the protocol Drum Roll uses).
 */

#define SMP_PADS 8
#define SMP_BANKS 4 /* Bank 1..4, matching the Mod Menu row */
/* Indexed by logical deck 0..3: azmod sends azmod_logical_deck() from the pad path and the mix
 * is entered with deck_slot(), the same index (see DRUM_SIDES). */
#define SMP_DECKS 4
#define SMP_FADE_IN 16   /* frames: no click at the start of a sample */
#define SMP_FADE_OUT 192 /* frames: a retriggered or cut voice fades instead of clicking */
/* The volume crosses its whole range (0 .. 200 %) in SMP_VOL_RAMP frames (about 5 ms), so a
 * change under a sounding sample does not click. */
#define SMP_VOL_RAMP 220
#define SMP_VOL_TOP 2.f /* 200 % */
/* Every sample is leveled: at 100 % volume its loudest 400 ms sit at -18 dBFS RMS. Turning one up
 * stops where its peak would pass -0.5 dBFS and at +12 dB; turning one down has no limit. Volume
 * above 100 % stops at the same peak. */
#define SMP_LVL_WINDOW 17640        /* frames: 400 ms */
#define SMP_LVL_TARGET_DB (-18.0)
#define SMP_LVL_PEAK_DB (-0.5)
#define SMP_LVL_BOOST_DB 12.0
#define SMP_LVL_SILENCE 0.001f      /* -60 dBFS: quieter than this at either end is not measured */

/* The loaded bank, published as a whole (see g_drum_smp). Flusher-owned while the gate is
 * closed; the audio thread reads it only between its gate check and its exit. */
static drum_sample g_smp_smp[SMP_PADS];
/* Each one's leveling gain and the most gain its peak allows, published and swapped with them.
 * The files' data is never rewritten: the mix multiplies. */
typedef struct {
    float lvl, max;
} smp_gain;
static smp_gain g_smp_gain[SMP_PADS];
static _Atomic int g_smp_gen = 0;           /* bumped after every swap */
static _Atomic int g_smp_loaded = 0;        /* the gate: 1 = the audio thread may read g_smp_smp */
static _Atomic int g_smp_rt_inflight = 0;   /* audio blocks inside smp_mix_block */
static _Atomic unsigned g_smp_mask = 0;     /* pads with a sample in the loaded bank */
static int g_smp_bank = 0;                  /* the loaded bank, 0 = none. Flusher only */
static _Atomic int g_smp_req_bank = 0;      /* azmod: the bank while the Sampler is on, 0 = off */
static _Atomic int g_smp_want_bank = 0;     /* a load the flusher has still to do (0 = none) */
static _Atomic int g_smp_banks_seen = 0;    /* bitmask of banks found on the stick */
static char g_smp_base[1024];               /* .../SAMPLER */
static _Atomic int g_smp_have_base = 0;
static dev_t g_smp_base_dev;
static ino_t g_smp_base_ino;
static int g_smp_discover_skip = 0;
static int g_smp_check_skip = 0;

/* Presses: one counter per (deck, pad), bumped by azmod. The audio thread starts the voice when
 * the count differs from the one it last served (g_smp_seen), so a press is never lost to a
 * block in flight and two presses inside one block restart the pad once. */
static _Atomic unsigned g_smp_trig[SMP_DECKS][SMP_PADS];
/* The pads' volume in percent of the files' own level, from azmod. */
static _Atomic int g_smp_vol_pct = 100;
/* The gain each deck's voices are at, on its way to the volume. Audio thread only. */
static float g_smp_vol[SMP_DECKS];
/* Pads sounding on each deck, published by the audio thread once per block (LEDs, tiles). */
static _Atomic unsigned g_smp_playing[SMP_DECKS];

typedef struct {
    const float *data;
    long frames;
    long pos;  /* -1 = idle */
    int fade;  /* tail voices: frames of fade left; 0 for a playing voice */
    int gen;   /* bank generation the pointer came from */
    smp_gain gain;
} smp_voice;
/* Audio thread only, except smp_reset_voices with the gate closed and the mix quiet. */
static smp_voice g_smp_voice[SMP_DECKS][SMP_PADS];
static smp_voice g_smp_tail[SMP_DECKS][SMP_PADS]; /* a restarted pad's previous hit, fading */
static unsigned g_smp_seen[SMP_DECKS][SMP_PADS];

/* The pad a file is for: 0..7 for `pad1` .. `pad8` with a .wav or .ogg extension (any letter
 * case), else -1. The whole base name must be `padN`: nothing before it, nothing between it and
 * the extension. */
static int smp_pad_for_name(const char *fn) {
    if (!fn || fn[0] == '.')
        return -1;
    const char *dot = strrchr(fn, '.');
    if (!dot || (strcasecmp(dot, ".wav") && strcasecmp(dot, ".ogg")))
        return -1;
    if (dot - fn != 4 || strncasecmp(fn, "pad", 3) || fn[3] < '1' || fn[3] > '8')
        return -1;
    return fn[3] - '1';
}

/* a file smp_load_bank would take: pad1..pad8 .wav/.ogg */
static int smp_file_usable(const char *fn) {
    return smp_pad_for_name(fn) >= 0;
}
/* Which banks hold a sample, as a bitmask (bit 0 = Bank 1), for the Mod Menu: a bank outside
 * it (a missing folder, or no pad file in it) is grayed there and never selected. */
static void smp_scan_banks(void) {
    int mask = 0;
    if (atomic_load_explicit(&g_smp_have_base, memory_order_relaxed)) {
        for (int b = 1; b <= SMP_BANKS; b++) {
            char want[64], path[1200];
            snprintf(want, sizeof want, "Bank %d", b);
            if (drum_dir_named(g_smp_base, want, path, sizeof path) &&
                smp_dir_has(path, smp_file_usable))
                mask |= 1 << (b - 1);
        }
    }
    atomic_store_explicit(&g_smp_banks_seen, mask, memory_order_relaxed);
}

/* Every voice idle and every press up to now served. Flusher only, with the gate closed and the
 * mix quiet (smp_rt_quiesce returned 1): the audio thread is not reading any of it. */
static void smp_reset_voices(void) {
    for (int d = 0; d < SMP_DECKS; d++) {
        for (int p = 0; p < SMP_PADS; p++) {
            g_smp_voice[d][p].pos = -1;
            g_smp_voice[d][p].data = NULL;
            g_smp_tail[d][p].pos = -1;
            g_smp_tail[d][p].data = NULL;
            g_smp_seen[d][p] = atomic_load_explicit(&g_smp_trig[d][p], memory_order_relaxed);
        }
        atomic_store_explicit(&g_smp_playing[d], 0u, memory_order_relaxed);
    }
}

/* Replace the loaded bank with `fresh` (bank 0 = none). Flusher only. Closes the gate, waits for
 * the audio thread to leave the mix, resets the voices, swaps, reopens the gate, then frees the
 * old samples. 1 = swapped; 0 = the audio thread did not leave in time: nothing the audio thread
 * can see was changed or freed, and the caller still owns `fresh`. */
static int smp_swap(drum_sample *fresh, const smp_gain *gain, int bank) {
    atomic_store_explicit(&g_smp_loaded, 0, memory_order_seq_cst);
    if (!smp_rt_quiesce(&g_smp_rt_inflight)) {
        if (g_smp_bank)
            atomic_store_explicit(&g_smp_loaded, 1, memory_order_release);
        return 0;
    }
    smp_reset_voices();
    drum_sample old[SMP_PADS];
    memcpy(old, g_smp_smp, sizeof old);
    memcpy(g_smp_smp, fresh, sizeof g_smp_smp);
    memcpy(g_smp_gain, gain, sizeof g_smp_gain);
    unsigned mask = 0;
    for (int p = 0; p < SMP_PADS; p++)
        if (g_smp_smp[p].data)
            mask |= 1u << p;
    g_smp_bank = bank;
    atomic_store_explicit(&g_smp_mask, mask, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_smp_gen, 1, memory_order_release);
    if (bank)
        atomic_store_explicit(&g_smp_loaded, 1, memory_order_release);
    for (int p = 0; p < SMP_PADS; p++)
        free(old[p].data);
    return 1;
}

/* The rule: the change in dB for a sample of this loudness and peak, both in dBFS. */
static double smp_level_db(double rms_db, double peak_db) {
    double db = SMP_LVL_TARGET_DB - rms_db;
    if (db > SMP_LVL_PEAK_DB - peak_db)
        db = SMP_LVL_PEAK_DB - peak_db;
    if (db > SMP_LVL_BOOST_DB)
        db = SMP_LVL_BOOST_DB;
    return db;
}
/* The gains for a decoded stereo sample (see SMP_LVL_*). Loudness is the RMS over both channels
 * of the loudest 400 ms, or of the whole sample if it is shorter; silence before and after the
 * sound is left out. A silent file is left as it is, at any volume. */
static smp_gain smp_level_gain(const float *data, long frames) {
    const smp_gain as_is = {1.f, SMP_VOL_TOP};
    long first = 0, last = frames;
    while (first < last && fabsf(data[first * 2]) < SMP_LVL_SILENCE &&
           fabsf(data[first * 2 + 1]) < SMP_LVL_SILENCE)
        first++;
    while (last > first && fabsf(data[last * 2 - 2]) < SMP_LVL_SILENCE &&
           fabsf(data[last * 2 - 1]) < SMP_LVL_SILENCE)
        last--;
    if (first >= last)
        return as_is;
    long win = last - first < SMP_LVL_WINDOW ? last - first : SMP_LVL_WINDOW;
    double sum = 0.0, loudest = 0.0, peak = 0.0;
    for (long i = first; i < last; i++) {
        double l = data[i * 2], r = data[i * 2 + 1];
        sum += l * l + r * r;
        if (i - first >= win) {
            double ol = data[(i - win) * 2], or_ = data[(i - win) * 2 + 1];
            sum -= ol * ol + or_ * or_;
        }
        if (i - first >= win - 1 && sum > loudest)
            loudest = sum;
        if (fabs(l) > peak)
            peak = fabs(l);
        if (fabs(r) > peak)
            peak = fabs(r);
    }
    double rms = sqrt(loudest / (2.0 * (double) win));
    if (!(rms > 0.0) || !(peak > 0.0))
        return as_is;
    smp_gain g;
    g.lvl = (float) pow(10.0, smp_level_db(20.0 * log10(rms), 20.0 * log10(peak)) / 20.0);
    g.max = (float) (pow(10.0, SMP_LVL_PEAK_DB / 20.0) / peak);
    return g;
}

/* Load one bank's eight pads and swap it in. Flusher thread only. A bank that is missing or has
 * no usable file is still swapped in, empty: its pads stay dark and play nothing, rather than
 * the previous bank playing under the new bank's number. For a pad with both a .wav and an .ogg
 * the .wav wins; between two files of the same type (a case-sensitive file system) the
 * byte-wise smaller name wins, so the choice never depends on directory order. */
static void smp_load_bank(int bank) {
    drum_sample fresh[SMP_PADS];
    memset(fresh, 0, sizeof fresh);
    smp_gain gain[SMP_PADS] = {{0.f, 0.f}};
    /* the banks on the stick as they are now: one written after the stick was found shows up
     * when the Sampler is turned on or a bank is picked */
    smp_scan_banks();
    char dir[1200], want[64];
    snprintf(want, sizeof want, "Bank %d", bank);
    char pick[SMP_PADS][256];
    memset(pick, 0, sizeof pick);
    if (atomic_load_explicit(&g_smp_have_base, memory_order_relaxed) &&
        drum_dir_named(g_smp_base, want, dir, sizeof dir)) {
        DIR *d = opendir(dir);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                int p = smp_pad_for_name(de->d_name);
                if (p < 0) {
                    if (de->d_name[0] != '.')
                        logln("sampler: bank %d skip '%s' -- not pad1..pad8 .wav/.ogg", bank,
                              de->d_name);
                    continue;
                }
                if (strlen(de->d_name) >= sizeof pick[p])
                    continue; /* cannot be: smp_pad_for_name admits 8-byte names only */
                if (pick[p][0]) {
                    int cur_wav = !strcasecmp(strrchr(pick[p], '.'), ".wav");
                    int new_wav = !strcasecmp(strrchr(de->d_name, '.'), ".wav");
                    if (cur_wav > new_wav || (cur_wav == new_wav && strcmp(pick[p], de->d_name) <= 0))
                        continue;
                }
                snprintf(pick[p], sizeof pick[p], "%s", de->d_name);
            }
            closedir(d);
        }
        for (int p = 0; p < SMP_PADS; p++) {
            if (!pick[p][0])
                continue;
            char path[1600];
            snprintf(path, sizeof path, "%s/%s", dir, pick[p]);
            long fr = 0;
            float *buf = !strcasecmp(strrchr(pick[p], '.'), ".ogg")
                             ? decode_ogg_stereo_44100(path, &fr, DRUM_MAX_FRAMES)
                             : drum_decode_wav(path, &fr);
            if (buf && fr > 0) {
                fresh[p].data = buf;
                fresh[p].frames = fr;
                gain[p] = smp_level_gain(buf, fr);
                logln("sampler: bank %d pad%d = %s (%ld frames, %+.1f dB)", bank, p + 1, pick[p],
                      fr, 20.0 * log10((double) gain[p].lvl));
            } else {
                logln("sampler: bank %d pad%d skip '%s' -- DECODE FAILED", bank, p + 1, pick[p]);
                free(buf);
            }
        }
    } else {
        logln("sampler: bank %d not found -- its pads are empty", bank);
    }
    if (!smp_swap(fresh, gain, bank)) {
        logln("sampler: bank %d NOT swapped -- the audio thread stayed in the mix for %d ms "
              "(trying again)",
              bank, DRUM_QUIESCE_MS);
        for (int p = 0; p < SMP_PADS; p++)
            free(fresh[p].data);
        int none = 0;
        atomic_compare_exchange_strong_explicit(&g_smp_want_bank, &none, bank,
                                                memory_order_relaxed, memory_order_relaxed);
        return;
    }
    logln("sampler: bank %d active (pads %02x)", bank,
          atomic_load_explicit(&g_smp_mask, memory_order_relaxed));
}

/* Called from the 200 ms flusher loop: finds the stick's SAMPLER folder and notices when it
 * goes or is replaced (as drum_service does), loads the bank the Mod Menu asks for, and frees
 * the samples when the Sampler is turned off. A loaded bank stays in memory when its stick
 * goes: it is RAM, and the pads keep working. */
static void sampler_service(void) {
    if (atomic_load_explicit(&g_smp_have_base, memory_order_relaxed)) {
        if (g_smp_check_skip > 0) {
            g_smp_check_skip--;
        } else {
            g_smp_check_skip = DRUM_BASE_CHECK_TICKS;
            if (!smp_dir_same(g_smp_base, g_smp_base_dev, g_smp_base_ino)) {
                logln("sampler: %s is gone or now another stick's -- searching again", g_smp_base);
                atomic_store_explicit(&g_smp_have_base, 0, memory_order_release);
                atomic_store_explicit(&g_smp_banks_seen, 0, memory_order_relaxed);
                g_smp_discover_skip = 0;
            }
        }
    }
    if (!atomic_load_explicit(&g_smp_have_base, memory_order_relaxed)) {
        if (g_smp_discover_skip > 0) {
            g_smp_discover_skip--;
        } else {
            g_smp_discover_skip = DRUM_DISCOVER_TICKS;
            char base[1024];
            struct stat st;
            if (smp_find_folder("SAMPLER", "AZSTEM_SAMPLER_DIR", base, sizeof base) &&
                stat(base, &st) == 0) {
                snprintf(g_smp_base, sizeof g_smp_base, "%s", base);
                g_smp_base_dev = st.st_dev;
                g_smp_base_ino = st.st_ino;
                g_smp_check_skip = DRUM_BASE_CHECK_TICKS;
                atomic_store_explicit(&g_smp_have_base, 1, memory_order_release);
                logln("sampler: base = %s", g_smp_base);
                smp_scan_banks();
                /* decode only while the Sampler is on: open files would hold up a USB STOP.
                 * This also reloads the bank from a stick that replaced the previous one. */
                int req = atomic_load_explicit(&g_smp_req_bank, memory_order_relaxed);
                if (req)
                    atomic_store_explicit(&g_smp_want_bank, req, memory_order_relaxed);
            }
        }
    }
    int req = atomic_load_explicit(&g_smp_req_bank, memory_order_relaxed);
    if (!req) {
        atomic_store_explicit(&g_smp_want_bank, 0, memory_order_relaxed);
        if (g_smp_bank) {
            drum_sample none[SMP_PADS];
            memset(none, 0, sizeof none);
            smp_gain gain[SMP_PADS] = {{0.f, 0.f}};
            if (smp_swap(none, gain, 0))
                logln("sampler: off -- samples freed");
        }
        return;
    }
    int want = atomic_exchange_explicit(&g_smp_want_bank, 0, memory_order_acq_rel);
    if (want >= 1 && want <= SMP_BANKS)
        smp_load_bank(want);
}

/* ---- RT: the voices and the additive mix ------------------------------- *
 * Additive and post-DSP, like the drum roll: a one-shot needs no tempo or key following, and
 * adding cannot clobber the track. It runs for every rendered deck whether it is playing,
 * paused or empty. */
/* The gain at frame `s` of a block that starts at `from` and heads for `to`. */
static inline float smp_vol_at(float from, float to, int s) {
    float d = (float) (s + 1) * (SMP_VOL_TOP / (float) SMP_VOL_RAMP);
    if (to > from)
        return from + d < to ? from + d : to;
    return from - d > to ? from - d : to;
}
static void smp_mix_voice(smp_voice *v, float **chans, int nch, int ns, int gen, float from,
                          float to) {
    if (v->pos < 0 || !v->data)
        return;
    if (v->gen != gen) { /* bank swapped */
        v->pos = -1;
        v->data = NULL;
        return;
    }
    for (int s = 0; s < ns; s++) {
        long p = v->pos;
        if (p >= v->frames || (v->fade < 0)) {
            v->pos = -1;
            v->data = NULL;
            return;
        }
        float g = 1.f;
        if (p < SMP_FADE_IN)
            g = (float) (p + 1) / (float) SMP_FADE_IN;
        long left = v->frames - p;
        if (left < SMP_FADE_OUT)
            g *= (float) left / (float) SMP_FADE_OUT;
        if (v->fade > 0) { /* a tail: fade to silence, then idle */
            g *= (float) v->fade / (float) SMP_FADE_OUT;
            if (--v->fade == 0)
                v->fade = -1;
        }
        /* volume on top of the leveling, never past what the sample's peak allows */
        float amp = smp_vol_at(from, to, s) * v->gain.lvl;
        g *= amp < v->gain.max ? amp : v->gain.max;
        chans[0][s] += v->data[p * 2] * g;
        if (nch > 1 && chans[1])
            chans[1][s] += v->data[p * 2 + 1] * g;
        v->pos = p + 1;
    }
}

static void smp_mix_block_in(int deck, float **chans, int nch, int ns) {
    if (deck < 0 || deck >= SMP_DECKS)
        return;
    /* seq_cst, after the seq_cst increment in smp_mix_block: see smp_rt_quiesce */
    if (!atomic_load_explicit(&g_smp_loaded, memory_order_seq_cst))
        return;
    int gen = atomic_load_explicit(&g_smp_gen, memory_order_acquire);
    float to = (float) atomic_load_explicit(&g_smp_vol_pct, memory_order_relaxed) / 100.f;
    int sounding = 0;
    for (int p = 0; p < SMP_PADS; p++) {
        const smp_voice *v = &g_smp_voice[deck][p], *t = &g_smp_tail[deck][p];
        sounding |= (v->pos >= 0 && v->data) || (t->pos >= 0 && t->data);
    }
    if (!sounding) /* nothing to click: the next hit starts at the volume set */
        g_smp_vol[deck] = to;
    float from = g_smp_vol[deck];
    unsigned playing = 0;
    for (int p = 0; p < SMP_PADS; p++) {
        smp_voice *v = &g_smp_voice[deck][p];
        unsigned t = atomic_load_explicit(&g_smp_trig[deck][p], memory_order_relaxed);
        if (t != g_smp_seen[deck][p]) {
            g_smp_seen[deck][p] = t;
            if (g_smp_smp[p].data && g_smp_smp[p].frames > 0) {
                if (v->pos >= 0 && v->data && v->gen == gen) { /* retrigger: fade the old hit */
                    g_smp_tail[deck][p] = *v;
                    g_smp_tail[deck][p].fade = SMP_FADE_OUT;
                }
                v->data = g_smp_smp[p].data;
                v->frames = g_smp_smp[p].frames;
                v->gain = g_smp_gain[p];
                v->pos = 0;
                v->fade = 0;
                v->gen = gen;
            }
        }
        smp_mix_voice(&g_smp_tail[deck][p], chans, nch, ns, gen, from, to);
        smp_mix_voice(v, chans, nch, ns, gen, from, to);
        if (v->pos >= 0 && v->data)
            playing |= 1u << p;
    }
    if (ns > 0) {
        g_smp_vol[deck] = smp_vol_at(from, to, ns - 1);
    }
    atomic_store_explicit(&g_smp_playing[deck], playing, memory_order_relaxed);
}

/* RT entry: counted, so a bank swap can wait for the audio thread to leave. */
static void smp_mix_block(int deck, float **chans, int nch, int ns) {
    atomic_fetch_add_explicit(&g_smp_rt_inflight, 1, memory_order_seq_cst);
    smp_mix_block_in(deck, chans, nch, ns);
    atomic_fetch_sub_explicit(&g_smp_rt_inflight, 1, memory_order_release);
}

/* ---- exported control surface (called by azmod, in-process) ----------- *
 * Atomic loads and stores only: azmod calls these from its bus threads. */
int azstem_sampler_available(void);
void azstem_sampler_bank(int bank);
void azstem_sampler_pad(int deck, int pad);
void azstem_sampler_volume(int percent);
unsigned azstem_sampler_state(int deck);

/* bit0..3 = banks present on the stick; 0 = no SAMPLER folder found. */
int azstem_sampler_available(void) {
    return atomic_load_explicit(&g_smp_banks_seen, memory_order_relaxed);
}
/* bank 1..SMP_BANKS: the Sampler is on with that bank (loaded now, and again from the next
 * stick); 0: the Sampler is off (its samples are freed). */
void azstem_sampler_bank(int bank) {
    if (bank < 0 || bank > SMP_BANKS)
        return;
    atomic_store_explicit(&g_smp_req_bank, bank, memory_order_relaxed);
    atomic_store_explicit(&g_smp_want_bank, bank, memory_order_relaxed);
}
/* A press of pad 0..7 on logical deck 0..3: that pad's sample starts from the top. */
void azstem_sampler_pad(int deck, int pad) {
    if (deck < 0 || deck >= SMP_DECKS || pad < 0 || pad >= SMP_PADS)
        return;
    atomic_fetch_add_explicit(&g_smp_trig[deck][pad], 1u, memory_order_relaxed);
}
/* The volume of every deck's pads, 100 = the leveled loudness; a sounding sample follows. */
void azstem_sampler_volume(int percent) {
    if (percent < 0 || percent > 200)
        return;
    atomic_store_explicit(&g_smp_vol_pct, percent, memory_order_relaxed);
}
/* bits 0..7: pads with a sample in the loaded bank; bits 8..15: pads sounding on this deck. */
unsigned azstem_sampler_state(int deck) {
    if (deck < 0 || deck >= SMP_DECKS)
        return 0;
    unsigned loaded = atomic_load_explicit(&g_smp_mask, memory_order_relaxed);
    unsigned playing = atomic_load_explicit(&g_smp_playing[deck], memory_order_relaxed);
    return (loaded & 0xFFu) | ((playing & 0xFFu) << 8);
}
