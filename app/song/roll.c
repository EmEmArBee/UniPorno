/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The roll. Every field draws from rng stream = its field index, so re-rolling one choice never shifts another.
   Each field's legal values and weights come from one place (cands), shared by the song roll, the dice and picks. */
#include <string.h>
#include "rng.h"
#include "roll.h"
#include "override.h"
#include "patterns_gen.h"

#define NC 128          /* largest candidate list: swing, 101 values */
#define NOVELTY_MIN 5
#define NOVELTY_PASSES 16

typedef struct { int16_t v[NC]; uint32_t w[NC]; int n; } cands_t;
enum { KEEP_ALL, KEEP_NE, KEEP_FAR2, KEEP_FAR6, KEEP_OTHER_FAMILY };

static const lib_prog_t *g_progs;
static int g_nprogs;

void roll_use_progs(const lib_prog_t *progs, int n)
{
    g_progs = progs;
    g_nprogs = progs ? n : 0;
}

static const lib_prog_t *progs(int *n)
{
    if (g_progs) {
        *n = g_nprogs;
        return g_progs;
    }
    *n = LIB_NPROGS;
    return LIB_PROGS;
}

static const lib_prog_t *prog_find(int id)
{
    int i, n;
    const lib_prog_t *p = progs(&n);
    for (i = 0; i < n; i++) if (p[i].id == id) return &p[i];
    return NULL;
}

static int prog_ok(const lib_prog_t *p, int mood, int mode)
{
    return p && (p->moods & (1 << mood)) && (p->modes & (1 << mode));
}

/* The roll draws approved entries only (patterns_gen.h's *_STATUS 1): a candidate plays only when picked (roll_set,
   the workbench). Over today's tables, every entry approved and in table order, the draws are as before. A test's
   table (roll_use_progs) is all approved. */
static int prog_drawn(const lib_prog_t *p, int mood, int mode)
{
    return prog_ok(p, mood, mode) && (g_progs || LIB_PROGS_STATUS[p - LIB_PROGS] == 1);
}

static int set_ok(int id, int mood)
{
    const lib_set_t *s = lib_set_by_id((uint8_t)id);
    return s && (s->moods & (1 << mood)) && lib_set_playable(s);
}

/* the mode has a progression the roll can draw (an approved one); any: or a candidate (a manual pick of the mode) */
static int mode_has(int mood, int mode, int any)
{
    int i, n;
    const lib_prog_t *p = progs(&n);
    for (i = 0; i < n; i++) if (any ? prog_ok(&p[i], mood, mode) : prog_drawn(&p[i], mood, mode)) return 1;
    return 0;
}
static int mode_has_prog(int mood, int mode) { return mode_has(mood, mode, 0); }

static int major_family(int mode) { return mode == MODE_IONIAN || mode == MODE_LYDIAN || mode == MODE_MIXOLYDIAN; }

static int family_of(int pattern_id)
{
    const lib_pattern_t *p = lib_pattern_by_id((uint8_t)pattern_id);
    return p ? p->family : -1;
}

/* Bars, a multiple of 4, with bars * 240 / bpm within 120-210 s (R3: 36-76 over 70-90 BPM). */
static int bars_lo(int bpm) { (void)bpm; return 48; }   /* UniPorno: 48-76 bars, 68-107 s at 160-176 BPM */
static int bars_hi(int bpm) { (void)bpm; return 76; }
static int clamp(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }

static uint32_t mix(uint32_t a, uint32_t b)   /* murmur3 finalizer over (a, b): fresh draws per pass / salt */
{
    uint32_t h = a ^ (b * 0x9E3779B9u);
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    h *= 0xC2B2AE35u;
    h ^= h >> 16;
    return h;
}

uint32_t roll_mix(uint32_t a, uint32_t b) { return mix(a, b); }

static void add(cands_t *c, int v, uint32_t w)
{
    if (c->n < NC) {
        c->v[c->n] = (int16_t)v;
        c->w[c->n] = w;
        c->n++;
    }
}

/* Integer triangle weight over [a, b] peaking at m. */
static uint32_t tri(int x, int a, int m, int b)
{
    return x <= m ? (uint32_t)(x - a + 1) * (uint32_t)(b - m) : (uint32_t)(b - x + 1) * (uint32_t)(m - a);
}

/* The drum pattern's draw by the set's flavor (spike, 2026-11-11): each family's share in percent, split evenly over
   its approved patterns, then tilted by the motion (motion_tilt). No zero: every family stays possible ("vary, not
   avoid"). The bossa pattern is removed (Sam, 2026-11-11): the bossa sets lean on the brushes, then the sparse
   and the half-time.         boom-bap  half-time  sparse  brushes */
static const uint8_t FAMILY_W[6][7] = {
    /* lofi: boom-bap's home; half-time for the slow, sad side */           {45, 30, 10, 15, 0, 0, 0},
    /* bossa: the brushes, then space */                                    {5, 18, 22, 55, 0, 0, 0},
    /* city pop: the busy, bright grooves */                                {50, 25, 10, 15, 0, 0, 0},
    /* neo-soul: boom-bap with ghost notes, half-time, the brushes */       {47, 25, 10, 18, 0, 0, 0},
    /* chillwave: the 808 half-time and sparse; little swing */             {17, 52, 28, 3, 0, 0, 0},
    /* jungle (UniPorno): the breaks only */                                {0, 0, 0, 0, 48, 30, 22},
};
#define BRUSH_KIT_X 3   /* a non-bossa set on the brushes kit (29, 32, 44): the brushes pattern x3 */

static uint32_t pattern_w(const song_roll_t *r, int i)
{
    const lib_set_t *s = lib_set_by_id((uint8_t)r->v[RF_SET]);
    int fl = s && s->flavor < 6 ? s->flavor : FL_LOFI, fam = LIB_PATTERNS[i].family, j, n = 0;
    uint32_t w;
    for (j = 0; j < LIB_NPATTERNS; j++) n += LIB_PATTERNS_STATUS[j] == 1 && LIB_PATTERNS[j].family == fam;
    w = FAMILY_W[fl][fam] * 840u / (uint32_t)(n ? n : 1);
    if (fam == PF_BRUSHES && s && s->kit == KIT_BRUSHES && fl != FL_BOSSA) w *= BRUSH_KIT_X;
    return w;
}

/* Every legal value of field f for roll r, with its weight. */
static void cands(const song_roll_t *r, int f, cands_t *c)
{
    static const uint8_t kind_w[3] = {40, 45, 15};
    int i, n, mood = r->v[RF_MOOD], mode = r->v[RF_MODE];
    const lib_prog_t *p;
    c->n = 0;
    switch (f) {
    case RF_KEY: for (i = 0; i < 12; i++) add(c, i, 1); break;
    case RF_TEMPO: for (i = 160; i <= 176; i++) add(c, i, i < 168 ? (uint32_t)(i - 159) : i <= 172 ? 9u : (uint32_t)(177 - i)); break;   /* UniPorno */
    case RF_MOTION: for (i = 20; i <= 80; i++) add(c, i, 1); break;
    case RF_MOOD: for (i = 0; i < 3; i++) add(c, i, 1); break;   /* UniPorno: sad, wistful, warm */
    case RF_MODE:
        for (i = 0; i < MODE_N; i++)
            if ((i == MODE_DORIAN || i == MODE_AEOLIAN) && mode_has_prog(mood, i)) add(c, i, LIB_MOODS[mood].mode_w[i] ? LIB_MOODS[mood].mode_w[i] : 1);   /* UniPorno: minor, Dorian or Aeolian */
        break;
    case RF_MAP: for (i = 0; i < LIB_NMAPS; i++) add(c, LIB_MAPS[i].id, 1); break;
    case RF_PROG: {
        int cnt[3] = {0, 0, 0};
        p = progs(&n);
        for (i = 0; i < n; i++) if (prog_drawn(&p[i], mood, mode) && p[i].kind <= PK_JAZZY) cnt[p[i].kind]++;
        for (i = 0; i < n; i++)   /* kind weights 40/45/15, spread evenly over the legal entries of each kind */
            if (prog_drawn(&p[i], mood, mode) && p[i].kind <= PK_JAZZY) add(c, p[i].id, kind_w[p[i].kind] * 840u / (uint32_t)cnt[p[i].kind]);
        break;
    }
    case RF_COLOR: for (i = 1; i < 3; i++) add(c, i, LIB_MOODS[mood].color_w[i] ? LIB_MOODS[mood].color_w[i] : 1u); break;   /* UniPorno: the richer colors only (9ths, 11ths: the chords of a liquid roll) */
    case RF_SET:   /* (with no sample bank, the synth sets only: lib_set_playable) */
        for (i = 0; i < LIB_NSETS; i++)
            if ((LIB_SETS[i].moods & (1 << mood)) && LIB_SETS[i].flavor == FL_JUNGLE && lib_set_playable(&LIB_SETS[i])) add(c, LIB_SETS[i].id, 1);   /* UniPorno's sets only */
        break;
    case RF_PATTERN:   /* by the set's flavor (FAMILY_W), leaning on the song's motion by each pattern's busyness */
        for (i = 0; i < LIB_NPATTERNS; i++)
            if (LIB_PATTERNS_STATUS[i] == 1)
                add(c, LIB_PATTERNS[i].id, motion_tilt((int)pattern_w(r, i), LIB_PATTERNS_BUSY[i], roll_motion(r)));
        break;
    case RF_SWING: for (i = 500; i <= 530; i++) add(c, i, tri(i, 500, 505, 530)); break;   /* UniPorno: nearly straight 16ths */
    case RF_DUST: for (i = 0; i <= 3; i++) add(c, i, 1); break;
    case RF_NOISE: for (i = 0; i <= 2; i++) add(c, i, 1); break;
    case RF_AMBIENCE: for (i = 1; i <= 6; i++) add(c, i, 1); break;   /* UniPorno: always a world (K4 is its level); 1 rain, 2 pond, 3 forest, 4 jungle, 5 city, 6 factory */   /* 0 none, 1 rain, 2 pond, 3 forest, 4 jungle, 5 city, 6 factory */
    case RF_BARS: for (i = bars_lo(r->v[RF_TEMPO]); i <= bars_hi(r->v[RF_TEMPO]); i += 4) add(c, i, 1); break;
    default: break;
    }
}

/* 1 when sets a and b (ids) put the same instruments on the comp and the lead: the same band to the ear, whatever
   else differs (Sam, 2026-11-13: two songs running with the same comp and lead) */
static int same_band(int a, int b)
{
    const lib_set_t *x = lib_set_by_id((uint8_t)a), *y = lib_set_by_id((uint8_t)b);
    return a == b || (x && y && x->chords == y->chords && x->lead == y->lead);
}

/* Drop candidates that fail the keep rule against ref. */
static void filter(cands_t *c, int f, int keep, int ref)
{
    int i, j = 0;
    for (i = 0; i < c->n; i++) {
        int v = c->v[i], d = v - ref, ok;
        switch (keep) {
        case KEEP_NE: ok = v != ref; break;
        case KEEP_FAR2: ok = d >= 2 || d <= -2; break;
        case KEEP_FAR6: ok = d >= 6 || d <= -6; break;
        case KEEP_OTHER_FAMILY: ok = f == RF_PATTERN ? family_of(v) != family_of(ref) : f == RF_SET ? !same_band(v, ref)
                                     : v != ref; break;
        default: ok = 1; break;
        }
        if (ok) {
            c->v[j] = c->v[i];
            c->w[j] = c->w[i];
            j++;
        }
    }
    c->n = j;
}

/* Weighted pick from stream (seed, f); uniform if every remaining weight is zero; -1 if empty. */
static int pick(const cands_t *c, uint32_t seed, int f)
{
    rng_t g;
    uint32_t tot = 0, x;
    int i;
    if (c->n == 0) return -1;
    /* the set's stream hashed apart: rng_seed's streams differ by a constant xor, and xorshift is linear, so the set's
       draw shares the mood's low bits (x % 4) and a mood's set count divisible by 2 or 4 left sets unreachable; the
       drum pattern's too, as its weights follow the motion's draw */
    rng_seed(&g, f == RF_SET ? mix(seed, 0x5E7u) : f == RF_PATTERN ? mix(seed, 0x9A7u) : seed, (uint32_t)f);
    for (i = 0; i < c->n; i++) tot += c->w[i];
    if (tot == 0) return c->v[rng_int(&g, c->n)];
    x = rng_next(&g) % tot;
    for (i = 0; i < c->n; i++) {
        if (x < c->w[i]) return c->v[i];
        x -= c->w[i];
    }
    return c->v[c->n - 1];
}

/* Re-roll field f under a keep rule; falls back to any legal value if the rule leaves none. 1 if it set a value. */
static int draw(song_roll_t *r, int f, uint32_t seed, int keep, int ref)
{
    cands_t c;
    int v;
    cands(r, f, &c);
    filter(&c, f, keep, ref);
    v = pick(&c, seed, f);
    if (v < 0 && keep != KEEP_ALL) {
        cands(r, f, &c);
        v = pick(&c, seed, f);
    }
    if (v < 0) return 0;
    r->v[f] = (int16_t)v;
    return 1;
}

/* Key flow: a circle-of-fifths neighbor of the last key, or its relative when the mode family flips. */
static void draw_key(song_roll_t *r, const song_roll_t *prev, uint32_t seed)
{
    cands_t c;
    int pk = prev->v[RF_KEY], pm = major_family(prev->v[RF_MODE]), cm = major_family(r->v[RF_MODE]);
    c.n = 0;
    add(&c, (pk + 7) % 12, 1);
    add(&c, (pk + 5) % 12, 1);
    if (pm && !cm) add(&c, (pk + 9) % 12, 1);         /* relative minor: down a minor third */
    if (!pm && cm) add(&c, (pk + 3) % 12, 1);         /* relative major: up a minor third */
    r->v[RF_KEY] = (int16_t)pick(&c, seed, RF_KEY);
}

static void clamp_bars(song_roll_t *r)
{
    int b = r->v[RF_BARS];
    b = (b + 2) / 4 * 4;
    r->v[RF_BARS] = (int16_t)clamp(b, bars_lo(r->v[RF_TEMPO]), bars_hi(r->v[RF_TEMPO]));
}

/* After a mood or mode change: keep mode, progression and set legal, re-picking only what became illegal (from the
   approved entries). picked: the mode was picked by hand (roll_set), where a mode only a candidate progression suits
   stands, with that candidate if the current progression doesn't suit it (the workbench's way to hear one; a mood
   change, the firmware's, keeps to the approved). */
static void fix_deps(song_roll_t *r, uint32_t seed, int picked)
{
    int mood = r->v[RF_MOOD], i, n;
    const lib_prog_t *p = progs(&n);
    if (!mode_has(mood, r->v[RF_MODE], picked) && !prog_ok(prog_find(r->v[RF_PROG]), mood, r->v[RF_MODE]))
        draw(r, RF_MODE, seed, KEEP_ALL, 0);
    if (!prog_ok(prog_find(r->v[RF_PROG]), mood, r->v[RF_MODE]) && !draw(r, RF_PROG, seed, KEEP_ALL, 0) && picked)
        for (i = 0; i < n; i++)
            if (prog_ok(&p[i], mood, r->v[RF_MODE])) { r->v[RF_PROG] = p[i].id; break; }
    if (!set_ok(r->v[RF_SET], mood)) draw(r, RF_SET, seed, KEEP_ALL, 0);
}

static int novelty(const song_roll_t *a, const song_roll_t *b)
{
    int d = 0, t = a->v[RF_TEMPO] - b->v[RF_TEMPO];
    d += a->v[RF_MAP] != b->v[RF_MAP];
    d += a->v[RF_PROG] != b->v[RF_PROG];
    d += a->v[RF_SET] != b->v[RF_SET];
    d += family_of(a->v[RF_PATTERN]) != family_of(b->v[RF_PATTERN]);
    d += a->v[RF_MODE] != b->v[RF_MODE];
    d += a->v[RF_DUST] != b->v[RF_DUST];
    d += a->v[RF_NOISE] != b->v[RF_NOISE];
    d += a->v[RF_AMBIENCE] != b->v[RF_AMBIENCE];
    d += t >= 6 || t <= -6;
    return d;
}

static int same_choice(const song_roll_t *a, const song_roll_t *b, int f)
{
    return f == RF_PATTERN ? family_of(a->v[f]) == family_of(b->v[f]) : a->v[f] == b->v[f];
}

void roll_song(const song_roll_t *prev_in, uint32_t seed, song_roll_t *out)
{
    static const int nov[7] = {RF_MAP, RF_SET, RF_PATTERN, RF_DUST, RF_NOISE, RF_AMBIENCE, RF_PROG};
    song_roll_t prev, r;
    cands_t c;
    int pass, i, secs;

    if (prev_in) prev = *prev_in;
    memset(&r, 0, sizeof r);
    r.seed = seed;
    draw(&r, RF_MOTION, seed, KEEP_ALL, 0);   /* first: the drum pattern (the bass, the strum) lean on it */
    draw(&r, RF_MOOD, seed, KEEP_ALL, 0);
    draw(&r, RF_MODE, seed, KEEP_ALL, 0);
    if (prev_in) draw_key(&r, &prev, seed);
    else draw(&r, RF_KEY, seed, KEEP_ALL, 0);
    draw(&r, RF_TEMPO, seed, prev_in ? KEEP_FAR6 : KEEP_ALL, prev_in ? prev.v[RF_TEMPO] : 0);
    draw(&r, RF_MAP, seed, KEEP_ALL, 0);
    draw(&r, RF_PROG, seed, KEEP_ALL, 0);
    draw(&r, RF_SET, seed, KEEP_ALL, 0);
    draw(&r, RF_PATTERN, seed, KEEP_ALL, 0);
    draw(&r, RF_COLOR, seed, KEEP_ALL, 0);
    draw(&r, RF_SWING, seed, KEEP_ALL, 0);
    draw(&r, RF_DUST, seed, KEEP_ALL, 0);
    draw(&r, RF_NOISE, seed, KEEP_ALL, 0);
    draw(&r, RF_AMBIENCE, seed, KEEP_ALL, 0);

    /* length: a target in 120-210 s (mode 150 s), to bars, clamped to the seconds rule */
    c.n = 0;
    for (i = 120; i <= 210; i++) add(&c, i, tri(i, 120, 150, 210));
    secs = pick(&c, seed, RF_BARS);
    r.v[RF_BARS] = (int16_t)(4 * ((secs * r.v[RF_TEMPO] + 480) / 960));
    clamp_bars(&r);

    /* novelty: re-roll the choices that match the last song from fresh draws; the last pass must differ */
    for (pass = 1; prev_in && pass <= NOVELTY_PASSES && novelty(&r, &prev) < NOVELTY_MIN; pass++) {
        uint32_t s = mix(seed, (uint32_t)pass);
        int keep = pass == NOVELTY_PASSES ? KEEP_OTHER_FAMILY : KEEP_ALL;
        if (r.v[RF_MODE] == prev.v[RF_MODE]) {
            draw(&r, RF_MODE, s, keep, prev.v[RF_MODE]);
            draw_key(&r, &prev, s);   /* the relative depends on the modes */
        }
        for (i = 0; i < 7; i++)
            if (same_choice(&r, &prev, nov[i])) draw(&r, nov[i], s, keep, prev.v[nov[i]]);
        if (!prog_ok(prog_find(r.v[RF_PROG]), r.v[RF_MOOD], r.v[RF_MODE]))
            draw(&r, RF_PROG, s, keep, prev.v[RF_PROG]);
    }
    /* never the last song's band again (its comp and lead both): another set, of any band but that one (any legal
       set if the mood has no other) */
    if (prev_in && same_band(r.v[RF_SET], prev.v[RF_SET]))
        draw(&r, RF_SET, mix(seed, 0xBA4Du), KEEP_OTHER_FAMILY, prev.v[RF_SET]);
    *out = r;
}

int roll_dice(song_roll_t *r, int field, uint32_t salt)
{
    uint32_t s = mix(mix(r->seed, 0xD1CEu), salt);
    cands_t c;
    int v;
    if (field < 0 || field >= RF_N) return 0;
    cands(r, field, &c);
    filter(&c, field, field == RF_TEMPO ? KEEP_FAR2 : KEEP_NE, r->v[field]);
    v = pick(&c, s, field);
    if (v < 0) return 0;
    r->v[field] = (int16_t)v;
    if (field == RF_TEMPO) clamp_bars(r);
    if (field == RF_MOOD || field == RF_MODE) fix_deps(r, s, 0);
    return 1;
}

int roll_set(song_roll_t *r, int field, int value)
{
    static const int16_t lo[RF_N] = {0, 140, 0, 0, 0, 0, 0, 0, 0, 0, 500, 0, 0, 0, 0};
    static const int16_t hi[RF_N] = {11, 180, 100, 3, MODE_N - 1, 255, 255, 2, 255, 255, 620, 3, 2, 1, 255};
    uint32_t s;
    if (field < 0 || field >= RF_N) return -1;
    if (field == RF_BARS) {
        r->v[RF_BARS] = (int16_t)clamp(value, 0, 1000);
        clamp_bars(r);
        return r->v[RF_BARS];
    }
    value = clamp(value, lo[field], hi[field]);
    switch (field) {
    case RF_MODE: if (!mode_has(r->v[RF_MOOD], value, 1)) return r->v[field]; break;   /* a candidate's mode too */
    case RF_MAP: if (!lib_map_by_id((uint8_t)value)) return r->v[field]; break;
    case RF_PROG: if (!prog_ok(prog_find(value), r->v[RF_MOOD], r->v[RF_MODE])) return r->v[field]; break;
    case RF_SET: if (!set_ok(value, r->v[RF_MOOD])) return r->v[field]; break;
    case RF_PATTERN: if (!lib_pattern_by_id((uint8_t)value)) return r->v[field]; break;
    default: break;
    }
    r->v[field] = (int16_t)value;
    s = mix(mix(r->seed, 0x5E7u), (uint32_t)(field << 8 | value));
    if (field == RF_TEMPO) clamp_bars(r);
    if (field == RF_MOOD || field == RF_MODE) fix_deps(r, s, field == RF_MODE);
    return value;
}

int roll_motion(const song_roll_t *r) { return r->v[RF_MOTION] - r->motion_moved; }

uint32_t motion_tilt(int weight, int busy, int motion)
{
    int m = motion < 20 ? 20 : motion > 80 ? 80 : motion, b = busy < 0 ? 0 : busy > 2 ? 2 : busy;
    return weight > 0 ? (uint32_t)weight * (uint32_t)(60 + (m - 50) * (b - 1)) : 0u;
}

int roll_seconds(const song_roll_t *r)
{
    return r->v[RF_TEMPO] > 0 ? r->v[RF_BARS] * 240 / r->v[RF_TEMPO] : 0;
}

/* the song's kit as rolled (a retired one: the device's app.c and the workbench's desk.js pick an approved one) */
int lib_song_kit(const song_roll_t *r)
{
    const lib_set_t *s = lib_set_by_id((uint8_t)r->v[RF_SET]);
    rng_t g;
    if (!s) return KIT_DUSTY;
    if (s->skit >= KIT_N || (!lib_samples() && s->kit < KIT_N)) return s->kit;   /* (no sample bank: the synth kit) */
    if (s->kit >= KIT_N) return s->skit;
    /* hashed apart (as the set's draw is): the streams' states differ by a constant xor and xorshift is linear */
    rng_seed(&g, mix(r->seed, 0x4B17u), 192);
    if (s->flavor == FL_JUNGLE) return rng_next(&g) % 10u < 7u ? s->skit : s->kit;   /* UniPorno: the room kit's breaks, mostly */
    return rng_next(&g) >> 31 ? s->skit : s->kit;
}

int lib_song_pad(const song_roll_t *r)
{
    const lib_set_t *s = lib_set_by_id((uint8_t)r->v[RF_SET]);
    rng_t g;
    int pct;
    if (!s) return INS_NONE;
    if (s->id == LIB_SET_WB || s->pad >= INS_NONE) return s->pad;
    /* hashed apart (as the kit's draw is): the streams' states differ by a constant xor and xorshift is linear */
    rng_seed(&g, mix(r->seed, 0xC401u), 197);
    pct = rng_int(&g, 100);
    if (s->flavor == FL_JUNGLE) {   /* UniPorno: the choir in one song of five, else any of eight pads (the set's own among them, 1 in 3), never the organ */
        static const uint8_t JP[8] = {INS_WARM_PAD, INS_STRINGS, INS_PAD_STR, INS_PAD_ENS, INS_PAD_VOX, INS_PAD_GODS, INS_PAD_SWEEP, INS_PAD_HOLO};
        if (pct < 20) return INS_CHOIR;
        return rng_int(&g, 3) == 0 ? s->pad : JP[rng_int(&g, 8)];
    }
    return pct < LIB_CHOIR_PCT ? INS_CHOIR
           : pct < LIB_CHOIR_PCT + LIB_ORGAN_PCT && s->chords != INS_ORGAN ? INS_ORGAN /* (never over organ keys) */
                                                                           : s->pad;
}

int lib_song_organ(const song_roll_t *r)
{
    rng_t g;
    /* hashed apart (as the kit's draw is): the streams' states differ by a constant xor and xorshift is linear */
    rng_seed(&g, mix(r->seed, 0x0D6Bu), 198);
    return rng_int(&g, 3);
}

int song_pad_on(const song_roll_t *r)
{
    rng_t g;
    if (song_ov()->pad_on >= 0) return song_ov()->pad_on != 0;
    { const lib_set_t *js = lib_set_by_id((uint8_t)r->v[RF_SET]); if (js && js->flavor == FL_JUNGLE) return 1; }   /* UniPorno: the pads are always there */
    /* hashed apart (as the kit's draw is): the streams' states differ by a constant xor and xorshift is linear */
    rng_seed(&g, mix(r->seed, 0x9AD0u), 195);
    return rng_int(&g, 100) < 67;
}

/* Cut-A-Dor's eight hat bars (cad.c's hats[], by Kid Bunka, GPL-3.0-only; bit i = step i): straight 8ths (0 and 4,
   so a figure may keep one bar plain), the hat under the backbeat dropped (1, 2), with a 16th pickup (3, 7), 16th
   pairs (5), the and of 3 moved a 16th later (6). Figure f plays bar f in bar A and bar (f + 3) % 8 in bar B, as
   cad_generate pairs them. */
static const uint16_t HAT_FIG[8] = {0x5555, 0x4545, 0x5545, 0x454D, 0x5555, 0x6565, 0x5955, 0x555D};

/* the hat figure's seed: the song's, or the drums' re-roll (drums_salt), hashed apart */
static uint32_t drums_seed(const song_roll_t *r, uint32_t k)
{
    return mix(song_ov_salted(r->seed, song_ov()->drums_salt), k);
}

static const lib_pattern_t *boombap(const song_roll_t *r)
{
    const lib_pattern_t *p = lib_pattern_by_id((uint8_t)r->v[RF_PATTERN]);
    return p && p->id != LIB_PATTERN_WB && p->family == PF_BOOMBAP && !p->two_bar ? p : NULL;
}

int lib_song_kick(const song_roll_t *r)
{
    rng_t g;
    int i, n = 0, k = song_ov()->kick;
    if (k == 1) return -1;                                   /* forced: the pattern's own */
    if (k >= 2) return k - 2 < KICK_NPHRASE ? k - 2 : -1;    /* forced: a phrase, approved or candidate */
    if (!boombap(r)) return -1;
    rng_seed(&g, mix(r->seed, 0x1C4Bu), 230);       /* (the song's seed: the bass's roots follow the kick) */
    if (rng_int(&g, 100) >= LIB_KICK_PCT) return -1;
    for (i = 0; i < KICK_NPHRASE; i++) n += KICK_PHRASE_STATUS[i] == 1;
    if (!n) return -1;
    n = rng_int(&g, n);
    for (i = 0; i < KICK_NPHRASE; i++)
        if (KICK_PHRASE_STATUS[i] == 1 && n-- == 0) return i;
    return -1;
}

int lib_song_hat_figure(const song_roll_t *r)
{
    rng_t g;
    if (!boombap(r)) return -1;
    rng_seed(&g, drums_seed(r, 0x4A75u), 231);
    if (rng_int(&g, 100) >= LIB_HATS_PCT) return -1;
    return rng_int(&g, 8);
}

unsigned lib_song_hits(const song_roll_t *r, const lib_pattern_t *p, int lane, int bar)
{
    int k, f;
    if (p->id != LIB_PATTERN_WB) {
        if (lane == D_KICK && (k = lib_song_kick(r)) >= 0)
            return bar & 1 ? KICK_PHRASE[k].b : KICK_PHRASE[k].a;
        if (lane == D_HAT && (f = lib_song_hat_figure(r)) >= 0)
            return HAT_FIG[(bar & 1 ? f + 3 : f) & 7];
    }
    return lib_lane_hits(p, lane, bar);
}

unsigned lib_song_ghosts(const song_roll_t *r, const lib_pattern_t *p, int lane, int bar)
{
    if (p->id != LIB_PATTERN_WB && lane == D_KICK && lib_song_kick(r) >= 0) return 0u;   /* a phrase is unghosted */
    return lib_lane_ghosts(p, lane, bar);
}
