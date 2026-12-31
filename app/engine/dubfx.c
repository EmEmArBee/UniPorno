/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DUB/VNL: the drop-in effects, the DUB delay and the DUB reverb (dubfx.h). The panel sets the state from the main
   loop; the render reads it. Every shared word is one aligned 32-bit (or smaller) value, so a read is never torn.
   The effects' names and the way they play (held, easing in and out) follow GIO-1 (MPL-2.0, Charles Vestal and Ian
   Guinan); the code is written here for VNL-1's master. Each effect has four values (K1-K4 while it is held). */
#include "dubfx.h"
#include <string.h>
#include "fastmath.h"
#include "voices.h"
#include "fx.h"

#define SR 44100.0f
#define DR (SR / 6.0f)                    /* the tape delay's rate (fx.c) */

const char *const DFX_NAME[DFX_N] = {"THROW", "TIME", "SWELL", "REVERB", "WASH", "FREEZE", "LOWPASS", "HIGHPASS",
                                     "SWEEP", "PHASER", "GATE", "DROP", "STUTTER", "ROLL", "TAPESTOP", "CRUSH", "REVERSE", "SIREN"};

/* the four values of each effect: their names (0: unused) and where they start */
static const char *const EP_NAME[DFX_N][4] = {
    [DFX_THROW] = {"SEND", "FEEDBACK", "TONE", "REVERB"},
    [DFX_TIME] = {"RATIO", "SEND", "FEEDBACK", "GLIDE"},
    [DFX_SWELL] = {"LEVEL", "RISE", "DECAY", "DAMPING"},
    [DFX_REVERB] = {"LEVEL", "DECAY", "DAMPING", "RETURN"},
    [DFX_WASH] = {"LEVEL", "DECAY", "DARK", "DUCK"},
    [DFX_FREEZE] = {"FILL", "DECAY", "DARK", "LEVEL"},
    [DFX_LOWPASS] = {"CUTOFF", "RESONANCE", "SPEED", "MIX"},
    [DFX_HIGHPASS] = {"CUTOFF", "RESONANCE", "SPEED", "MIX"},
    [DFX_SWEEP] = {"RANGE", "RESONANCE", "RATE", "MIX"},
    [DFX_PHASER] = {"RATE", "DEPTH", "FEEDBACK", "MIX"},
    [DFX_GATE] = {"RATE", "DUTY", "DEPTH", "SMOOTH"},
    [DFX_DROP] = {"MODE", 0, 0, 0},
    [DFX_STUTTER] = {"LENGTH", "TONE", 0, 0},
    [DFX_ROLL] = {"START", "RAMP", "CRESCENDO", "TONE"},
    [DFX_TAPESTOP] = {"STOP", "START", "CURVE", 0},
    [DFX_CRUSH] = {"BITS", "RATE", "MIX", "DRIVE"},
    [DFX_REVERSE] = {"LENGTH", "TONE", 0, 0},
    [DFX_SIREN] = {"PITCH", "FALL", "LFO RATE", "LEVEL"}};   /* (the siren: four of its sixteen, see siren_map) */
static const int8_t EP_DEF[DFX_N][4] = {
    [DFX_THROW] = {70, 55, 45, 20}, [DFX_TIME] = {75, 60, 60, 50},    [DFX_SWELL] = {80, 50, 50, 50},
    [DFX_REVERB] = {60, 60, 40, 50}, [DFX_WASH] = {70, 80, 60, 50},   [DFX_FREEZE] = {50, 90, 35, 60},
    [DFX_LOWPASS] = {30, 30, 50, 100}, [DFX_HIGHPASS] = {40, 30, 50, 100}, [DFX_SWEEP] = {60, 60, 50, 100},
    [DFX_PHASER] = {55, 80, 70, 100}, [DFX_GATE] = {70, 50, 90, 30},  [DFX_DROP] = {0, 0, 0, 0},
    [DFX_STUTTER] = {70, 100, 0, 0}, [DFX_ROLL] = {50, 50, 70, 100},  [DFX_TAPESTOP] = {40, 40, 50, 0},
    [DFX_CRUSH] = {50, 40, 100, 20}, [DFX_REVERSE] = {60, 100, 0, 0}, [DFX_SIREN] = {0, 0, 0, 0}};

/* ------------------------------------------------------------------------------------------------ the panel's --- */
static volatile uint32_t held;            /* the effects held (bit DFX_*) */
static volatile unsigned aim;             /* the mixer keys held with them: role bits, 0 the master */
static volatile uint32_t master_mask;     /* the effects acting on the master now */
static volatile uint8_t dl_on, rv_on;
static volatile int16_t dl_p[4] = {45, 55, 50, 50};   /* time, feedback, tone, send (0..100) */
static volatile int16_t rv_p[4] = {50, 50, 50, 30};   /* decay, damping, send, level */
static volatile int16_t ep[DFX_N][4];

#define U(fx, k) ((float)ep[fx][k] * 0.01f)
static float pow2(float x) { return fm_exp2f(x); }

static const uint8_t ROLES[6] = {V_CHORD, V_BASS, V_LEAD, V_CANDY, V_PAD, V_KICK};

/* UniPorno's four macros (0-100): K1 cutoff, K2 resonance (the master's low-pass, always there once either moves),
   K3 complexity (the UI's: the song's motion), K4 world openness (the ambience's level, the drums stepping back); a part's
   mixer key held while K1 or K2 turns gives that part its own cutoff or resonance (mcut, mres by ROLES' index; the lower cutoff and
   the higher resonance of the master's and the part's rule) */
#define DU_MACRO_STEP 5   /* a detent: 5 %, so one turn of the knob (about 20 detents) is 0 to 100 */
static uint8_t mac[4] = {100, 15, 50, 40};
static uint8_t mcut[6] = {100, 100, 100, 100, 100, 100}, mres[6];
/* the macros' filter sits on each part's bus, before the sends (so before the DUB delay and reverb, which then ring unfiltered): the
   cutoff is the bus filter's amount (200 Hz at 100 % of the amount, open from 97 on: a log sweep, every step of it heard), the resonance its ladder's */
static float part_lp(int k) { int c = mac[0] < mcut[k] ? mac[0] : mcut[k]; return c >= 97 ? 0.0f : 1.0f - (float)c * 0.01f; }
static float part_q(int k) { int q = mac[1] > mres[k] ? mac[1] : mres[k]; return (float)q * 0.01f; }

/* an effect held with a mixer key: the filters go to that bus (Sweep: both part closed); the others always act on the
   master */
static void retarget(void)
{
    uint32_t h = held, m = h;
    unsigned a = aim;
    int k;
    if (a) m &= (uint32_t)~(1u << DFX_LOWPASS | 1u << DFX_HIGHPASS | 1u << DFX_SWEEP);
    master_mask = m;
    for (k = 0; k < 6; k++) {
        int on = a >> ROLES[k] & 1u;
        float lp = 0.0f, hp = 0.0f;
        if (on && (h >> DFX_LOWPASS & 1u)) lp = 0.98f - 0.80f * U(DFX_LOWPASS, 0);
        if (on && (h >> DFX_HIGHPASS & 1u)) hp = 0.25f + 0.65f * U(DFX_HIGHPASS, 0);
        if (on && (h >> DFX_SWEEP & 1u)) {
            lp = lp > 0.6f ? lp : 0.6f;
            hp = hp > 0.5f ? hp : 0.5f;
        }
        lp = lp > part_lp(k) ? lp : part_lp(k);
        vx_dub_filter(ROLES[k], lp, hp);
        vx_dub_res(ROLES[k], part_q(k));
    }
}

void dubfx_init(void)
{
    int f, k;
    for (f = 0; f < DFX_N; f++)
        for (k = 0; k < 4; k++)
            ep[f][k] = EP_DEF[f][k];
    held = 0;
    aim = 0;
    retarget();
    fx_world_level((float)mac[3] * 0.01f);
    vx_world_mix((float)mac[3] * 0.01f);
    dl_on = rv_on = 0;
}

static void tape_send(int on)
{
    vx_dub_tape(on, 0.15f + 0.45f * U(DFX_TAPESTOP, 0), 0.02f + 0.23f * U(DFX_TAPESTOP, 1),
                pow2((U(DFX_TAPESTOP, 2) - 0.5f) * 3.0f));
}

void dubfx_hold(int fx, int on)
{
    if (fx < 0 || fx >= DFX_N) return;
    held = (uint32_t)(on ? held | 1u << fx : held & ~(1u << fx));
    retarget();
    if (fx == DFX_TAPESTOP) tape_send(on);
}

void dubfx_aim(unsigned roles)
{
    aim = roles;
    retarget();
}

int dubfx_held(void) { return held; }

static int16_t step_val(int16_t v, int detents)
{
    v = (int16_t)(v + detents * 2);
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

int dubfx_macro_val(int k) { return k >= 0 && k < 4 ? mac[k] : 0; }

/* a macro turned (a detent is 5 %): with role bits (a part's mixer key held) K1 and K2 are that part's own; returns the value */
int dubfx_macro_turn(int k, int detents, unsigned roles)
{
    int v, i;
    if (k < 0 || k > 3) return 0;
    if (roles && k < 2) {
        v = -1;
        for (i = 0; i < 6; i++)
            if (roles >> ROLES[i] & 1u) {
                uint8_t *p = k == 0 ? &mcut[i] : &mres[i];
                int x = (int)*p + detents * DU_MACRO_STEP;
                *p = (uint8_t)(x < 0 ? 0 : x > 100 ? 100 : x);
                if (v < 0) v = *p;
            }
        retarget();
        return v < 0 ? 0 : v;
    }
    v = (int)mac[k] + detents * DU_MACRO_STEP;
    mac[k] = (uint8_t)(v < 0 ? 0 : v > 100 ? 100 : v);
    if (k < 2) {
        retarget();
    } else if (k == 3) {
        fx_world_level((float)mac[3] * 0.01f);
        vx_world_mix((float)mac[3] * 0.01f);
    }
    return mac[k];
}

void dubfx_siren_knob(int page, int k, int detents);
static void siren_map(int k, int *page, int *kk)   /* the FX page's four: pitch, fall, LFO rate, level */
{
    static const int8_t P[4] = {SIP_OSC, SIP_OSC, SIP_LFO, SIP_OSC}, K[4] = {0, 2, 0, 3};
    *page = P[k];
    *kk = K[k];
}

void dubfx_shape(int fx, int k, int detents)
{
    if (fx == DFX_SIREN && k >= 0 && k < 4) {
        int p, kk;
        siren_map(k, &p, &kk);
        dubfx_siren_knob(p, kk, detents);
        return;
    }
    if (fx < 0 || fx >= DFX_N || k < 0 || k > 3 || !EP_NAME[fx][k]) return;
    ep[fx][k] = step_val(ep[fx][k], detents);
    if (fx == DFX_LOWPASS || fx == DFX_HIGHPASS) retarget();
    if (fx == DFX_TAPESTOP && (held >> DFX_TAPESTOP & 1u)) tape_send(1);
}
int dubfx_siren_val(int page, int k);
int dubfx_shape_val(int fx, int k)
{
    if (fx == DFX_SIREN && k >= 0 && k < 4) {
        int p, kk;
        siren_map(k, &p, &kk);
        return dubfx_siren_val(p, kk);
    }
    return fx >= 0 && fx < DFX_N && k >= 0 && k < 4 ? ep[fx][k] : 0;
}
const char *dubfx_shape_name(int fx, int k) { return fx >= 0 && fx < DFX_N && k >= 0 && k < 4 ? EP_NAME[fx][k] : 0; }

static int put(char *out, int max, const char *s)
{
    int n = 0;
    while (s[n] && n < max - 1) { out[n] = s[n]; n++; }
    out[n] = 0;
    return n;
}
int dubfx_shape_text(int fx, int k, char *out, int max)
{
    int v = dubfx_shape_val(fx, k), n = 0;
    char t[4];
    if (fx == DFX_DROP && k == 0)
        return put(out, max, v < 25 ? "DRUMS+BASS" : v < 50 ? "DRUMS" : v < 75 ? "BASS" : "NO DRUMS");
    if ((fx == DFX_STUTTER || fx == DFX_GATE || fx == DFX_ROLL) && k == 0)   /* (UniPorno: five rates, a half note to a 32nd) */
        return put(out, max, v < 20 ? "1/2" : v < 40 ? "1/4" : v < 60 ? "1/8" : v < 80 ? "1/16" : "1/32");
    if (fx == DFX_REVERSE && k == 0)
        return put(out, max, v < 25 ? "1/32" : v < 50 ? "1/16" : v < 75 ? "1/8" : "MAX");
    if (v >= 100) t[n++] = '1', t[n++] = '0', t[n++] = '0';
    else {
        if (v >= 10) t[n++] = (char)('0' + v / 10);
        t[n++] = (char)('0' + v % 10);
    }
    t[n] = 0;
    return put(out, max, t);
}

void dubfx_delay(int on) { dl_on = (uint8_t)(on != 0); }
void dubfx_reverb(int on) { rv_on = (uint8_t)(on != 0); }
int dubfx_delay_is_on(void) { return dl_on; }
int dubfx_reverb_is_on(void) { return rv_on; }
void dubfx_delay_knob(int k, int detents)
{
    if (k >= 0 && k < 4) dl_p[k] = step_val(dl_p[k], detents);
}
void dubfx_reverb_knob(int k, int detents)
{
    if (k >= 0 && k < 4) rv_p[k] = step_val(rv_p[k], detents);
}
int dubfx_delay_val(int k) { return k >= 0 && k < 4 ? dl_p[k] : 0; }
int dubfx_reverb_val(int k) { return k >= 0 && k < 4 ? rv_p[k] : 0; }

unsigned dubfx_drop_mask(void)
{
    unsigned keep, all = 1u << V_CHORD | 1u << V_LEAD | 1u << V_CANDY | 1u << V_PAD | 1u << V_BASS | 1u << V_KICK;
    int v = ep[DFX_DROP][0];
    if (!(held >> DFX_DROP & 1u)) return 0u;
    keep = v < 25 ? (1u << V_BASS | 1u << V_KICK) : v < 50 ? 1u << V_KICK : v < 75 ? 1u << V_BASS : all & ~(1u << V_KICK);
    return all & ~keep;
}

/* ------------------------------------------------------------------------------------------------ the render's --- */
static float amt[DFX_N];                  /* each effect's amount now, 0..1, eased */
static float s16_len = 8269.0f;           /* samples a 16th (80 BPM until told) */
static uint32_t gate_n;                   /* samples into the gate's step */
static float gate_g = 1.0f;
static float lp_s[2][2], hp_s[2][2], sv_low[2], sv_band[2], ph_z[2][6], ph_fb[2];
static float sw_ph, phs_ph, fr_age, roll_g = 1.0f, roll_t, cr_s[2];
static uint32_t cr_n;

/* ----------------------------------------------------------------------------------------------- the meters --- */
static volatile float mt_sub, mt_mid;
static float mt_lo_lp, mt_hi_lp, mt_lo_e, mt_hi_e;
float dubfx_meter_sub(void) { return mt_sub; }
float dubfx_meter_mid(void) { return mt_mid; }

/* two band envelopes of the mix: a one-pole low-pass at about 150 Hz (the kick, the bass) and the signal less a one-pole
   at about 400 Hz (the mids, the highs), each followed (about 5 ms up, 120 ms down) and scaled to a usable 0..1 */
static void meter_block(const float *l, const float *r, uint32_t n)
{
    static const float KLO = 0.0210f, KHI = 0.0560f;      /* 1 - exp(-2 pi f / 44100) at 150 and 400 Hz */
    const float up = 0.0045f, dn = 0.00019f;               /* per sample: ~5 ms attack, ~120 ms release */
    uint32_t i;
    for (i = 0; i < n; i++) {
        float x = 0.5f * (l[i] + r[i]), lo, hi, a;
        mt_lo_lp += KLO * (x - mt_lo_lp);
        mt_hi_lp += KHI * (x - mt_hi_lp);
        lo = mt_lo_lp;
        hi = x - mt_hi_lp;
        a = lo < 0.0f ? -lo : lo;
        mt_lo_e += (a > mt_lo_e ? up : dn) * (a - mt_lo_e);
        a = hi < 0.0f ? -hi : hi;
        mt_hi_e += (a > mt_hi_e ? up : dn) * (a - mt_hi_e);
    }
    mt_lo_lp = fm_flush(mt_lo_lp);
    mt_hi_lp = fm_flush(mt_hi_lp);
    {
        float s = mt_lo_e * 6.5f, m = mt_hi_e * 10.0f;
        mt_sub = s > 1.0f ? 1.0f : s;
        mt_mid = m > 1.0f ? 1.0f : m;
    }
}

static float lerp(float a, float b, float t) { return a + (b - a) * t; }

/* a two-pole state-variable filter's step (Chamberlin): low and band in s[0], s[1]; f from the cutoff, q the damping */
static inline float svf_step(float *s, float x, float f, float q, int hp)
{
    float high;
    s[0] = fm_flush(s[0] + f * s[1]);
    high = x - s[0] - q * s[1];
    s[1] = fm_flush(s[1] + f * high);
    return hp ? high : s[0];
}
static inline float svf_f(float fc)
{
    if (fc > 7000.0f) fc = 7000.0f;
    return 2.0f * fm_sinf(3.14159265f * fc / SR);
}

/* ----------------------------------------------------------------------------------------------- the siren --- */
const char *const SIW_NAME[SIW_N] = {"SINE", "SQUARE", "TRIANGLE", "SAW", "INV SAW", "NOISE"};
const char *const SIP_NAME[SIP_N] = {"OSC", "LFO", "ENV", "SEND", "RISER"};
static const char *const SI_LAB[SIP_N][4] = {{"PITCH", "RISE", "FALL", "LEVEL"},
                                             {"RATE", "DEPTH", "SHAPE", "TREMOLO"},   /* (SHAPE: 0 the waveform's own, then SIW_*+1) */
                                             {"ATTACK", "RELEASE", "CUTOFF", "RESONANCE"},
                                             {"DELAY", "REVERB", "DRIVE", "START"},   /* (START: 0 from zero, 1 as it fell, 2 resume) */
                                             {"LEVEL", "LENGTH", "BRIGHT", "RANDOM"}};
static volatile int16_t si_p[SIP_N][4] = {{50, 0, 0, 4}, {30, 25, 0, 0}, {0, 40, 80, 20}, {50, 30, 0, 1}, {6, 50, 50, 50}};
static volatile uint8_t si_gate, si_wave;
static float si_amp, si_sw, si_ph, si_lfo, si_lp[2], si_nz, si_sh;   /* si_sh: the noise LFO's held value */
static float ri_amp;                                                 /* the riser's level now (below) */
static uint32_t si_rng = 12345u;

#define SU(p, k) ((float)si_p[p][k] * 0.01f)

void dubfx_siren_key(int wave, int on)
{
    if (wave >= 0 && wave < SIW_N) si_wave = (uint8_t)wave;
    if (on && !si_gate) {
        int mode = si_p[SIP_SEND][3];                     /* START: 0 from zero, 1 as it fell, 2 resume where it was */
        if (mode == 0) si_sw = 0.0f;
        if (mode < 2) si_lfo = 0.0f;                      /* (the LFO starts with the key: a square starts high) */
    }
    si_gate = (uint8_t)(on != 0);
}
int dubfx_siren_wave(void) { return si_wave; }
int dubfx_riser_active(void);
int dubfx_siren_active(void) { return si_gate || si_amp > 0.001f || dubfx_riser_active(); }
int dubfx_keep(void) { return dl_on || rv_on || dubfx_siren_active(); }
void dubfx_siren_knob(int page, int k, int detents)
{
    if (page < 0 || page >= SIP_N || k < 0 || k > 3 || !SI_LAB[page][k]) return;
    if (page == SIP_LFO && k == 2) {                         /* the shape: one choice a detent */
        int v = si_p[page][k] + (detents > 0 ? 1 : -1);
        si_p[page][k] = (int16_t)(v < 0 ? 0 : v > SIW_N ? SIW_N : v);
        return;
    }
    if (page == SIP_SEND && k == 3) {                        /* the start: from zero, as it fell, resume */
        int v = si_p[page][k] + (detents > 0 ? 1 : -1);
        si_p[page][k] = (int16_t)(v < 0 ? 0 : v > 2 ? 2 : v);
        return;
    }
    si_p[page][k] = step_val(si_p[page][k], detents);
}
int dubfx_siren_val(int page, int k) { return page >= 0 && page < SIP_N && k >= 0 && k < 4 ? si_p[page][k] : 0; }
const char *dubfx_siren_label(int page, int k) { return page >= 0 && page < SIP_N && k >= 0 && k < 4 ? SI_LAB[page][k] : 0; }
int dubfx_siren_text(int page, int k, char *out, int max)
{
    int v = dubfx_siren_val(page, k), n = 0;
    char t[4];
    if (page == SIP_LFO && k == 2) return put(out, max, v == 0 ? "FOLLOWS KEY" : SIW_NAME[v - 1]);
    if (page == SIP_SEND && k == 3) return put(out, max, v == 0 ? "FROM ZERO" : v == 1 ? "AS IT FELL" : "RESUME");
    if (page == SIP_RISER && k == 1) return put(out, max, v < 17 ? "X0.5" : v < 34 ? "X0.7" : v < 67 ? "X1" : v < 84 ? "X1.5" : "X2");
    if (v >= 100) t[n++] = '1', t[n++] = '0', t[n++] = '0';
    else {
        if (v >= 10) t[n++] = (char)('0' + v / 10);
        t[n++] = (char)('0' + v % 10);
    }
    t[n] = 0;
    return put(out, max, t);
}

/* the siren, added to the music mono (n samples). Pitch: 100 Hz .. 2.3 kHz, rising while held (RISE semitones, over about
   half a second) and falling back over FALL; the LFO on the pitch and the amplitude; a low-pass; a drive */
static void siren_run(float *m, uint32_t n, float *sx)
{
    uint32_t i;
    int gate = si_gate, wave = si_wave, lshape;
    float base, rise, tfall, lvl, lrate, ldepth, trem, atk, rel, cut, q, drive, ka, kr, kfall, krise, sf;
    if (!gate && si_amp < 0.0005f) {
        si_amp = 0.0f;
        if (si_p[SIP_SEND][3] != 2) si_sw = 0.0f;           /* (resume keeps the pitch it reached) */
        if (sx) memset(sx, 0, n * sizeof *sx);
        return;
    }
    base = 100.0f * pow2(4.5f * SU(SIP_OSC, 0));
    rise = 36.0f * SU(SIP_OSC, 1);
    tfall = 0.10f * pow2(5.3f * SU(SIP_OSC, 2));
    lvl = 0.5f * SU(SIP_OSC, 3);
    lrate = 0.2f * pow2(6.2f * SU(SIP_LFO, 0));
    ldepth = 12.0f * SU(SIP_LFO, 1);
    lshape = si_p[SIP_LFO][2] ? si_p[SIP_LFO][2] - 1 : wave;   /* (the LFO is the key's own waveform, unless chosen) */
    trem = SU(SIP_LFO, 3);
    atk = 0.002f * pow2(8.0f * SU(SIP_ENV, 0));
    rel = 0.05f * pow2(6.3f * SU(SIP_ENV, 1));
    cut = fm_minf(300.0f * pow2(5.3f * SU(SIP_ENV, 2)), 7000.0f);
    q = 1.8f - 1.6f * SU(SIP_ENV, 3);
    drive = SU(SIP_SEND, 2);
    ka = 1.0f - fm_expf(-1.0f / (atk * SR));
    kr = 1.0f - fm_expf(-1.0f / (rel * SR));
    kfall = 1.0f - fm_expf(-1.0f / (tfall * SR));
    krise = 1.0f - fm_expf(-1.0f / (0.5f * SR));
    sf = svf_f(cut);
    for (i = 0; i < n; i++) {
        float lf, st, f, o, y;
        if (gate) {
            si_amp += (1.0f - si_amp) * ka;
            si_sw += (1.0f - si_sw) * krise;
        } else {
            si_amp += (0.0f - si_amp) * kr;
            if (si_p[SIP_SEND][3] != 2) si_sw += (0.0f - si_sw) * kfall;   /* (resume: the pitch stays where it was) */
        }
        {
            float lp0 = si_lfo;
            si_lfo += lrate / SR;
            if (si_lfo >= 1.0f) {
                si_lfo -= (float)(int)si_lfo;
                si_rng = si_rng * 1664525u + 1013904223u;
                si_sh = (float)(int32_t)si_rng * (1.0f / 2147483648.0f);   /* (noise: a new value each turn) */
            }
            (void)lp0;
        }
        switch (lshape) {
        case SIW_SQUARE: lf = si_lfo < 0.5f ? 1.0f : -1.0f; break;
        case SIW_TRIANGLE: lf = 4.0f * (si_lfo < 0.5f ? si_lfo : 1.0f - si_lfo) - 1.0f; break;
        case SIW_SAW: lf = 2.0f * si_lfo - 1.0f; break;
        case SIW_ISAW: lf = 1.0f - 2.0f * si_lfo; break;
        case SIW_NOISE: lf = si_sh; break;
        default: lf = fm_sinf(FM_TWO_PI * si_lfo); break;
        }
        st = si_sw * rise + lf * ldepth;
        f = fm_minf(base * pow2(st / 12.0f), 8000.0f);
        si_ph += f / SR;
        si_ph -= (float)(int)si_ph;
        switch (wave) {
        case SIW_SQUARE: o = si_ph < 0.5f ? 0.7f : -0.7f; break;
        case SIW_TRIANGLE: o = 4.0f * (si_ph < 0.5f ? si_ph : 1.0f - si_ph) - 1.0f; break;
        case SIW_SAW: o = 2.0f * si_ph - 1.0f; break;
        case SIW_ISAW: o = 1.0f - 2.0f * si_ph; break;
        case SIW_NOISE: {                       /* white noise through a low-pass that follows the pitch */
            float kk = fm_minf(0.95f, 2.0f * FM_TWO_PI * f / SR);
            si_rng = si_rng * 1664525u + 1013904223u;
            si_nz += kk * ((float)(int32_t)si_rng * (1.0f / 2147483648.0f) - si_nz);
            o = si_nz * 1.6f;
            break;
        }
        default: o = fm_sinf(FM_TWO_PI * si_ph); break;
        }
        y = o * si_amp * lvl * (1.0f - trem * (0.5f - 0.5f * lf));
        {   /* the filter (two-pole), then the drive */
            float s[2];
            s[0] = si_lp[0]; s[1] = si_lp[1];
            y = svf_step(s, y, sf, q, 0);
            si_lp[0] = s[0]; si_lp[1] = s[1];
        }
        if (drive > 0.0f) y = fm_tanhf(y * (1.0f + 6.0f * drive)) * 0.7f;
        m[i] += y;
        if (sx) sx[i] = y;
    }
}


/* ------------------------------------------------------------------------------------------------ the risers --- */
/* A white-noise riser, one a press, 2 / 4 / 8 / 16 beats of the song's tempo (the keys C D E F of the top in the LFO mode), each its
   own: C a short high-passed sweep; D a resonant band sweep with a random tremolo; E a band sweep gated by random steps that quicken
   and fill; F a long band sweep that crescendos, its cutoff fluttering by random steps. RANDOM (0-100) scales what each press
   draws by chance (the cutoff it starts from, the resonance, the gate's pattern, the flutter); LENGTH scales the beats, BRIGHT the
   top of the sweep, LEVEL the volume. It ends with a short tail. */
static uint8_t ri_on, ri_kind;
static float ri_t, ri_len, ri_s[2], ri_f0, ri_f1, ri_q, ri_expo, ri_gate, ri_trate, ri_tdepth, ri_tph, ri_shv, ri_stepn, ri_prob;
static uint32_t ri_rng = 99991u, ri_seq;
static const uint8_t RI_BEATS[4] = {2, 4, 8, 16};
static float ri_rnd(void)
{
    ri_rng = ri_rng * 1664525u + 1013904223u;
    return (float)(ri_rng >> 8) * (1.0f / 16777216.0f);
}
int dubfx_riser_active(void) { return ri_on; }

void dubfx_riser(int kind)
{
    float r = SU(SIP_RISER, 3), br = pow2((SU(SIP_RISER, 2) - 0.5f) * 2.0f), len = pow2((SU(SIP_RISER, 1) - 0.5f) * 2.0f);
    if (kind < 0 || kind > 3) return;
    ri_rng ^= (++ri_seq) * 2654435761u;
    ri_kind = (uint8_t)kind;
    ri_len = (float)RI_BEATS[kind] * 4.0f * s16_len * len;
    ri_t = ri_tph = ri_stepn = ri_shv = ri_s[0] = ri_s[1] = 0.0f;
    ri_gate = 1.0f;
    ri_prob = 1.0f;
    ri_trate = ri_tdepth = 0.0f;
    switch (kind) {
    case 0:  ri_f0 = 300.0f * pow2((ri_rnd() - 0.5f) * 1.2f * r); ri_f1 = 9000.0f * br; ri_q = 1.0f - 0.4f * r * ri_rnd(); ri_expo = 1.5f; break;
    case 1:  ri_f0 = 250.0f * pow2((ri_rnd() - 0.5f) * 1.2f * r); ri_f1 = 6000.0f * br; ri_q = 0.35f + 0.2f * r * ri_rnd();
             ri_expo = 1.2f; ri_trate = 4.0f + 8.0f * ri_rnd(); ri_tdepth = 0.35f + 0.4f * r; break;
    case 2:  ri_f0 = 200.0f * pow2((ri_rnd() - 0.5f) * 1.2f * r); ri_f1 = 5000.0f * br; ri_q = 0.5f - 0.2f * r * ri_rnd();
             ri_expo = 1.3f; break;
    default: ri_f0 = 100.0f * pow2((ri_rnd() - 0.5f) * 1.2f * r); ri_f1 = 9000.0f * br; ri_q = 0.40f + 0.25f * r * ri_rnd();
             ri_expo = 2.0f; break;
    }
    if (ri_f1 > 7000.0f) ri_f1 = 7000.0f;
    ri_on = 1;
}

static float riser_gain(void), riser_sdly(void), riser_srev(void);   /* (the sends page's riser column, below) */
static void riser_run(float *m, uint32_t n, float *sx, float *sy)
{
    uint32_t i;
    float lvl = 0.8f * SU(SIP_RISER, 0) * riser_gain(), r = SU(SIP_RISER, 3), sf = 0.0f, sd = riser_sdly(), sr_ = riser_srev();
    if (!ri_on) {
        ri_amp = 0.0f;
        return;
    }
    for (i = 0; i < n; i++) {
        float u = ri_t / ri_len, env, nz, y;
        if (u > 1.0f) u = 1.0f;
        if (((uint32_t)i & 31u) == 0u) {                     /* the sweep's cutoff, now and then */
            float fc = ri_f0 * fm_expf(fm_powf(u > 0.0f ? u : 1e-6f, ri_expo * 0.55f) * fm_logf(ri_f1 / ri_f0));
            if (ri_kind == 3) fc *= pow2((ri_shv - 0.5f) * 0.8f * r);   /* (the long one: its random flutter) */
            sf = svf_f(fc);
        } else if (sf == 0.0f)
            sf = svf_f(ri_f0);
        env = fm_powf(u > 0.0f ? u : 1e-6f, ri_expo);
        if (ri_t < 220.0f) env *= ri_t / 220.0f;             /* (5 ms in) */
        if (ri_t > ri_len) {                                 /* the tail: 120 ms */
            float tl = 1.0f - (ri_t - ri_len) / (0.12f * SR);
            if (tl <= 0.0f) {
                ri_on = 0;
                ri_amp = 0.0f;
                return;
            }
            env = tl;
        }
        /* the random gate (E: steps that quicken and fill; F: flutter's steps) and the tremolo (D) */
        if (ri_kind == 2 || ri_kind == 3) {
            float per = 4.0f * s16_len / (ri_kind == 2 ? 2.0f + 14.0f * u * u : 1.0f + 7.0f * u);
            ri_stepn += 1.0f;
            if (ri_stepn >= per) {
                float dens = ri_kind == 2 ? 0.5f + 0.5f * u : 1.0f;
                ri_stepn = 0.0f;
                ri_shv = ri_rnd();
                ri_prob = ri_kind == 2 ? (ri_rnd() < 1.0f - r * (1.0f - dens) ? 1.0f : 0.0f) : 1.0f;
            }
            ri_gate += (ri_prob - ri_gate) * 0.012f;
        } else
            ri_gate = 1.0f;
        if (ri_kind == 1) {
            ri_tph += ri_trate / SR;
            ri_tph -= (float)(int)ri_tph;
            env *= 1.0f - ri_tdepth * (0.5f - 0.5f * fm_sinf(FM_TWO_PI * ri_tph));
        }
        ri_rng = ri_rng * 1664525u + 1013904223u;
        nz = (float)(int32_t)ri_rng * (1.0f / 2147483648.0f);
        y = svf_step(ri_s, nz, sf, ri_q, ri_kind == 0);      /* C: the high output; the others the band: ri_s[1] */
        if (ri_kind != 0) y = ri_s[1] * ri_q;
        y = fm_clampf(y * env * ri_gate * lvl * 2.0f, -1.0f, 1.0f);
        m[i] += y;
        if (sx) sx[i] += y * sd;
        if (sy) sy[i] += y * sr_;
        ri_amp = env * ri_gate;
        ri_t += 1.0f;
    }
}

void dubfx_siren(float *m, uint32_t n, float *sx, float *sy)
{
    uint32_t i;
    siren_run(m, n, sx);
    if (sy)
        for (i = 0; i < n; i++) sy[i] = sx ? sx[i] : 0.0f;   /* (the siren's own sends: the same for the delay and the reverb) */
    riser_run(m, n, sx, sy);
}

/* ----------------------------------------------------------------------------------------------- the sends --- */
/* the parts' sends: the chain (snd_fx), the DUB delay (snd_dub), UniPorno: the DUB reverb (snd_rev); the last column is the riser's:
   its LEVEL in snd_fx (50: as the riser was in DUB/VNL, loud; it starts at 16) and its sends to the delay and the reverb */
#define RISER_LVL0 16
static volatile int16_t snd_fx[DS_NS] = {50, 0, 50, 50, 50, RISER_LVL0};   /* the bass: 0, it had none */
static volatile int16_t snd_dub[DS_NS] = {50, 50, 50, 50, 50, 50};
static volatile int16_t snd_rev[DS_NS] = {50, 50, 50, 50, 50, 50};
float dubfx_send_fx(int part) { return part >= 0 && part < DS_N ? 0.02f * (float)snd_fx[part] : 1.0f; }
float dubfx_send_dub(int part) { return part >= 0 && part < DS_N ? 0.02f * (float)snd_dub[part] : 1.0f; }
float dubfx_send_rev(int part) { return part >= 0 && part < DS_N ? 0.02f * (float)snd_rev[part] : 1.0f; }
static float riser_gain(void) { return 0.02f * (float)snd_fx[DS_RISER]; }
static float riser_sdly(void) { return 0.02f * (float)snd_dub[DS_RISER]; }
static float riser_srev(void) { return 0.02f * (float)snd_rev[DS_RISER]; }
void dubfx_sends_reset(void)
{
    int p;
    for (p = 0; p < DS_NS; p++) {
        snd_fx[p] = p == DS_BASS ? 0 : p == DS_RISER ? RISER_LVL0 : 50;
        snd_dub[p] = 50;
        snd_rev[p] = 50;
    }
}
int dubfx_sends_custom(void)
{
    int p;
    for (p = 0; p < DS_NS; p++)
        if ((p < DS_N && snd_fx[p] != (p == DS_BASS ? 0 : 50)) || snd_dub[p] != 50 || snd_rev[p] != 50) return 1;   /* (the riser's level is not a send: the mix's own sums stay) */
    return 0;
}
void dubfx_send_knob(int part, int which, int detents)
{
    if (part < 0 || part >= DS_NS) return;
    if (which == 2) snd_rev[part] = step_val(snd_rev[part], detents);
    else if (which) snd_dub[part] = step_val(snd_dub[part], detents);
    else snd_fx[part] = step_val(snd_fx[part], detents);
}
int dubfx_send_val(int part, int which) { return part < 0 || part >= DS_NS ? 0 : which == 2 ? snd_rev[part] : which ? snd_dub[part] : snd_fx[part]; }

/* ---------------------------------------------------------------------------------------------- the pedalboard --- */
static volatile uint8_t pd_off;           /* a bit per pedal: bypassed */
/* the pedals' values: 50 is the chain's own (the numbers VNL-1 always had); not every pedal has any */
static volatile int16_t pd_p[PD_N][4] = {{50, 50, 50, 50}, {50, 50, 50, 50}, {50, 50, 50, 50}, {50, 50, 50, 50},
                                         {50, 50, 50, 50}, {50, 50, 50, 50}, {50, 50, 50, 50}, {50, 50, 50, 50}};
static const char *const PD_LAB[PD_N][4] = {[PD_NOISE] = {"LEVEL", 0, 0, 0}, [PD_CHORUS] = {"DEPTH", 0, 0, 0},
                                            [PD_DELAY] = {"RETURN", "FEEDBACK", "TONE", 0},
                                            [PD_REVERB] = {"RETURN", "DECAY", "DAMPING", 0}};
const char *dubfx_pedal_label(int pedal, int k) { return pedal >= 0 && pedal < PD_N && k >= 0 && k < 4 ? PD_LAB[pedal][k] : 0; }
int dubfx_pedal_val(int pedal, int k) { return pedal >= 0 && pedal < PD_N && k >= 0 && k < 4 ? pd_p[pedal][k] : 0; }
void dubfx_pedal_knob(int pedal, int k, int detents)
{
    if (pedal >= 0 && pedal < PD_N && k >= 0 && k < 4 && PD_LAB[pedal][k]) pd_p[pedal][k] = step_val(pd_p[pedal][k], detents);
}

void dubfx_pedal_set(int pedal, int on)
{
    if (pedal < 0 || pedal >= PD_N) return;
    pd_off = (uint8_t)(on ? pd_off & ~(1u << pedal) : pd_off | 1u << pedal);
}
int dubfx_pedal_is_on(int pedal) { return pedal >= 0 && pedal < PD_N ? !(pd_off >> pedal & 1u) : 1; }
unsigned dubfx_stage_off(void)
{
    unsigned m = 0;
    if (pd_off >> PD_FILTERS & 1u) m |= VX_OFF_FILTERS;
    if (pd_off >> PD_MUD & 1u) m |= VX_OFF_MUD;
    if (pd_off >> PD_COMP & 1u) m |= VX_OFF_COMP;
    if (pd_off >> PD_GLUE & 1u) m |= VX_OFF_GLUE;
    if (pd_off >> PD_CHORUS & 1u) m |= VX_OFF_CHORUS;
    if (pd_off >> PD_DELAY & 1u) m |= VX_OFF_DELAY;
    return m;
}
int dubfx_plate_off(void) { return pd_off >> PD_REVERB & 1u; }

void dubfx_wet(dubfx_wet_t *w)
{
    float th = amt[DFX_THROW], tm = amt[DFX_TIME], sw = amt[DFX_SWELL], rvA = amt[DFX_REVERB], wa = amt[DFX_WASH],
          fr = amt[DFX_FREEZE];
    int dl = dl_on, rv = rv_on;
    float krt = 0.485f, klp = 0.788f, out = 1.0f, send, fb, fill, sdl, srv, pfb;
    if (pd_p[PD_REVERB][1] != 50) krt = 0.485f + ((float)pd_p[PD_REVERB][1] - 50.0f) * 0.0097f;   /* (the reverb pedal's own values) */
    if (pd_p[PD_REVERB][2] != 50) klp = 0.788f + ((float)pd_p[PD_REVERB][2] - 50.0f) * 0.0042f;
    if (pd_p[PD_REVERB][0] != 50) out = 0.02f * (float)pd_p[PD_REVERB][0];
    memset(w, 0, sizeof *w);
    w->dl_glide = 1.0f;
    w->dry_duck = 1.0f;
    /* the DUB delay: time 0.06 s to about 1.08 s, feedback up to 110 %, tone 300 Hz to 3.1 kHz, send */
    w->dl_time_s = dl ? 0.06f * pow2(4.17f * (float)dl_p[0] / 100.0f) : 0.0f;
    /* Time: the delay's time scaled (halved at the start), its glide quick so the repeats bend like a tape, and a send and a
       feedback so the repeats are there to hear */
    w->dl_time_mul = pow2(-(U(DFX_TIME, 0) - 0.5f) * 4.0f * tm);
    w->dl_glide = 1.0f + tm * (4.0f * pow2((U(DFX_TIME, 3) - 0.5f) * 4.0f) - 1.0f);
    pfb = pd_p[PD_DELAY][1] == 50 ? 0.35f : 0.35f * (float)pd_p[PD_DELAY][1] / 50.0f;   /* (the delay pedal: the song's own feedback) */
    fb = dl ? 1.1f * (float)dl_p[1] / 100.0f : pfb;
    if (th > 0.001f) fb = fm_maxf(fb, lerp(0.35f, 0.20f + 0.75f * U(DFX_THROW, 1), th));
    if (tm > 0.001f) fb = fm_maxf(fb, lerp(0.35f, 0.30f + 0.60f * U(DFX_TIME, 2), tm));
    sdl = (si_amp + ri_amp) * 0.6f * SU(SIP_SEND, 0);   /* the siren's and the risers' sends: they lean on the delay and the reverb */
    srv = (si_amp + ri_amp) * 0.5f * SU(SIP_SEND, 1);
    if (sdl > 0.002f) fb = fm_maxf(fb, 0.35f + 0.40f * SU(SIP_SEND, 0));
    w->dl_fb = (dl || th > 0.001f || tm > 0.001f || sdl > 0.002f || pd_p[PD_DELAY][1] != 50) ? fb : -1.0f;
    if (dl) {
        float fc = 300.0f * pow2(3.4f * (float)dl_p[2] / 100.0f);
        w->dl_lpk = 1.0f - fm_expf(-FM_TWO_PI * fc / DR);
    } else if (th > 0.001f) {
        float fc = 300.0f * pow2(3.4f * U(DFX_THROW, 2));
        w->dl_lpk = 1.0f - fm_expf(-FM_TWO_PI * fc / DR);
    } else if (pd_p[PD_DELAY][2] != 50) {          /* the delay pedal's tone: 2.2 kHz at 50, half a octave a notch of 10 */
        float fc = 2200.0f * pow2(((float)pd_p[PD_DELAY][2] - 50.0f) / 20.0f), k = 1.0f - fm_expf(-FM_TWO_PI * fc / DR);
        w->dl_lpk = k > 0.98f ? 0.98f : k;
    }
    w->dl_ret = pd_p[PD_DELAY][0] == 50 ? 1.0f : 0.02f * (float)pd_p[PD_DELAY][0];
    w->ch_depth = pd_p[PD_CHORUS][0] == 50 ? 1.0f : 0.02f * (float)pd_p[PD_CHORUS][0];
    w->dl_send = (dl ? 0.45f * (float)dl_p[3] / 100.0f : 0.0f) + th * (0.12f + 0.50f * U(DFX_THROW, 0)) +
                 tm * 0.45f * U(DFX_TIME, 1) + sdl;
    w->dl_send_mul = dl ? 0.0f : 1.0f;     /* the DUB delay on: the delay is the DUB's, fed by the DUB sends, not the parts' own sends into the chain */
    /* the DUB reverb and the effects that lean on it */
    if (rv) {
        krt = 0.40f + 0.52f * (float)rv_p[0] / 100.0f;
        klp = 0.95f - 0.70f * (float)rv_p[1] / 100.0f;
        out = 0.4f + 2.0f * (float)rv_p[3] / 100.0f;
    }
    send = rv ? 0.35f * (float)rv_p[2] / 100.0f : 0.0f;
    send += th * 0.30f * U(DFX_THROW, 3) + srv;
    send += rvA * (0.04f + 0.30f * U(DFX_REVERB, 0));
    krt = lerp(krt, fm_maxf(krt, 0.55f + 0.40f * U(DFX_REVERB, 1)), rvA);
    klp = lerp(klp, 0.95f - 0.70f * U(DFX_REVERB, 2), rvA);
    out = lerp(out, 0.4f + 2.0f * U(DFX_REVERB, 3), rvA);
    send += sw * (0.05f + 0.40f * U(DFX_SWELL, 0));
    krt = lerp(krt, fm_maxf(krt, 0.60f + 0.35f * U(DFX_SWELL, 2)), sw);
    klp = lerp(klp, 0.95f - 0.70f * U(DFX_SWELL, 3), sw);
    send += wa * (0.08f + 0.50f * U(DFX_WASH, 0));
    krt = lerp(krt, fm_maxf(krt, 0.70f + 0.28f * U(DFX_WASH, 1)), wa);
    klp = lerp(klp, 0.95f - 0.75f * U(DFX_WASH, 2), wa);
    w->dry_duck = 1.0f - 0.85f * U(DFX_WASH, 3) * wa;
    /* Freeze: the mix is fed to the reverb for the fill time (it takes the room), then nothing more goes in and the tank
       rings on, its decay near 1 */
    fill = 0.10f + 0.60f * U(DFX_FREEZE, 0);
    if (fr > 0.001f) {
        if (fr_age < fill) send += 0.35f;
        krt = lerp(krt, 0.90f + 0.099f * U(DFX_FREEZE, 1), fr);
        klp = lerp(klp, 0.95f - 0.80f * U(DFX_FREEZE, 2), fr);
        out = lerp(out, 0.3f + 1.5f * U(DFX_FREEZE, 3), fr);
        w->rv_in = fr_age < fill ? 1.0f : 0.0f;
    } else
        w->rv_in = 1.0f;
    w->rv_krt = krt;
    w->rv_klp = klp;
    w->rv_send = send;
    w->rv_send_mul = rv ? 0.0f : 1.0f;     /* (the DUB reverb on: the plate is the DUB's the same way) */
    w->rv_out = out;
}

/* Stutter and Roll ride the song's stutter engine (voices.c, as G5 does): a slice of the mix is caught at a 16th and
   repeated while the key is held. Stutter repeats it unchanged; Roll halves it every RAMP steps, down to a 64th, and the
   master swells with it. Tape stop is the voices.c's own (vx_dub_tape). */
static uint8_t sr_mode, sr_ph;            /* 1 stutter, 2 roll; 0 idle, 1 catching, 2 repeating, 3 letting go */
static int sr_wait, sr_cnt, sr_lvl, sr_steps;
static uint32_t sr_base;

static float sr_lp(int fx)
{
    float u = U(fx, fx == DFX_ROLL ? 3 : 1);
    return u >= 0.95f ? 0.0f : 600.0f * pow2(5.0f * u);
}
static int sr_div32(int fx)           /* a slice's length in 32nds: a half, a quarter, an 8th, a 16th, a 32nd (UniPorno) */
{
    int v = ep[fx][0];
    return v < 20 ? 16 : v < 40 ? 8 : v < 60 ? 4 : v < 80 ? 2 : 1;
}
static int gate_sixteenths(void)      /* the gate's step in 16ths (UniPorno: 8, 4, 2, 1; the 32nd: 0.5, kept as 1 for the grid's reset) */
{
    int v = ep[DFX_GATE][0];
    return v < 20 ? 8 : v < 40 ? 4 : v < 60 ? 2 : 1;
}

void dubfx_step(float s16, int st)
{
    uint32_t m = held;
    int want = (m >> DFX_STUTTER & 1u) ? 1 : (m >> DFX_ROLL & 1u) ? 2 : (m >> DFX_REVERSE & 1u) ? 3 : 0;
    if (s16 > 100.0f) s16_len = s16;
    { int gd = gate_sixteenths(); if (gd <= 1 || (st % gd) == 0) gate_n = 0; }   /* the gate's step starts on the grid (2: even 16ths; a half: every 8th) */
    if (!sr_ph) {
        if (want && !vx_stutter_held() && !vx_stuttering() && !vx_dub_tape_active()) {
            int fx = want == 1 ? DFX_STUTTER : want == 2 ? DFX_ROLL : DFX_REVERSE,
                d = want == 3 ? (ep[DFX_REVERSE][0] < 25 ? 1 : ep[DFX_REVERSE][0] < 50 ? 2 : ep[DFX_REVERSE][0] < 75 ? 4 : 0)
                             : sr_div32(fx);                   /* (Reverse's MAX: the whole buffer, d 0) */
            float wlen;
            sr_mode = (uint8_t)want;
            sr_base = d ? (uint32_t)((float)d * 0.5f * s16_len) : vx_stutter_max();
            vx_stutter_hold(1, sr_base, sr_lp(fx));
            wlen = (float)(sr_base > vx_stutter_max() ? vx_stutter_max() : sr_base) / s16_len;
            sr_wait = (int)(wlen + 0.999f);
            if (sr_wait < 1) sr_wait = 1;
            sr_lvl = sr_cnt = sr_steps = 0;
            sr_ph = 1;
        }
        return;
    }
    {
        int fx = sr_mode == 1 ? DFX_STUTTER : sr_mode == 2 ? DFX_ROLL : DFX_REVERSE;
        if (want != sr_mode && sr_ph != 3) {              /* let go (or the other key): live again, then free it */
            vx_stutter_hold(0, 0, sr_lp(fx));
            sr_ph = 3;
            return;
        }
        if (sr_ph == 3) {
            vx_stutter_free();
            vx_stutter_rev(0);
            sr_ph = 0;
            sr_steps = 0;
        } else if (sr_ph == 1) {
            if (--sr_wait <= 0) {
                vx_stutter_rev(sr_mode == 3);                 /* (Reverse: the caught slice runs backwards) */
                vx_stutter_hold(2, 0, sr_lp(fx));
                sr_ph = 2;
                sr_cnt = 0;
            }
        } else if (sr_mode == 2) {                        /* Roll: every RAMP steps a halving, to a 64th */
            int every = 1 + (int)(U(DFX_ROLL, 1) * 3.0f + 0.5f);
            sr_steps++;
            if (++sr_cnt >= every && sr_lvl < 3) {
                sr_lvl++;
                sr_cnt = 0;
                vx_stutter_hold(3, sr_lvl == 3 ? sr_base >> 3 : sr_base >> sr_lvl, sr_lp(fx));
            }
        }
    }
}

static inline float ease_k(uint32_t n, float tau) { return 1.0f - fm_expf(-(float)n / (SR * tau)); }

static float atk_tau(int i)
{
    switch (i) {
    case DFX_SWELL: return 0.05f + 2.0f * U(DFX_SWELL, 1);
    case DFX_WASH: return 0.15f;
    case DFX_LOWPASS: case DFX_HIGHPASS: return 0.01f * pow2(6.0f * (1.0f - U(i, 2)));
    default: return 0.03f;
    }
}
static float rel_tau(int i)
{
    switch (i) {
    case DFX_SWELL: return 0.7f;
    case DFX_WASH: return 0.6f;
    case DFX_REVERB: return 0.4f;
    case DFX_LOWPASS: case DFX_HIGHPASS: return 0.015f * pow2(6.0f * (1.0f - U(i, 2)));
    default: return 0.25f;
    }
}

void dubfx_block(float *l, float *r, uint32_t n)
{
    uint32_t m = master_mask;
    meter_block(l, r, n);                  /* (the home screen's cones: the mix as it comes, before the effects) */
    int i, c;
    float aLP, aHP, aSW, aPH, aGT, aCR;
    float g0 = roll_g, g1 = 1.0f;
    for (i = 0; i < DFX_N; i++) {
        float t = (float)(m >> i & 1u);
        amt[i] += (t - amt[i]) * ease_k(n, t > amt[i] ? atk_tau(i) : rel_tau(i));
        if (amt[i] < 0.0005f && t == 0.0f) amt[i] = 0.0f;
    }
    if (m >> DFX_FREEZE & 1u) fr_age += (float)n / SR; else fr_age = 0.0f;
    /* Roll's crescendo: the master swells while it runs and drops back when it is let go */
    if (sr_mode == 2 && sr_ph == 2) {
        float prog = (float)sr_steps / 10.0f;
        g1 = 0.55f + (0.50f + 0.80f * U(DFX_ROLL, 2)) * (prog > 1.0f ? 1.0f : prog) * 0.9f;
        if (g1 > 1.35f) g1 = 1.35f;
    }
    roll_g = g1;
    aLP = amt[DFX_LOWPASS]; aHP = amt[DFX_HIGHPASS]; aSW = amt[DFX_SWEEP]; aPH = amt[DFX_PHASER]; aGT = amt[DFX_GATE]; aCR = amt[DFX_CRUSH];
    if (aLP + aHP + aSW + aPH + aGT + aCR == 0.0f) {
        gate_g = 1.0f;
        gate_n += n;
        if (g0 != 1.0f || g1 != 1.0f)
            for (i = 0; i < (int)n; i++) {
                float g = g0 + (g1 - g0) * ((float)i / (float)n);
                l[i] *= g;
                r[i] *= g;
            }
        return;
    }
    {
        float kq_lp = 1.8f - 1.65f * U(DFX_LOWPASS, 1), kq_hp = 1.8f - 1.65f * U(DFX_HIGHPASS, 1);
        float f_lp = 0.0f, f_hp = 0.0f, sf = 0.0f, sq = 0.0f, swmix = 0.0f, pfb = 0.0f, pmix = 0.0f;
        float lpmix = U(DFX_LOWPASS, 3), hpmix = U(DFX_HIGHPASS, 3);
        float cr_L = pow2(13.0f - 11.0f * U(DFX_CRUSH, 0)) * 0.5f, cr_hold = 1.0f + 31.0f * U(DFX_CRUSH, 1) * U(DFX_CRUSH, 1);
        float cr_mix = U(DFX_CRUSH, 2), cr_drv = 1.0f + 3.0f * U(DFX_CRUSH, 3);
        float pa[2] = {0.0f, 0.0f};
        float gperiod = s16_len * (ep[DFX_GATE][0] < 20 ? 8.0f : ep[DFX_GATE][0] < 40 ? 4.0f : ep[DFX_GATE][0] < 60 ? 2.0f : ep[DFX_GATE][0] < 80 ? 1.0f : 0.5f);
        float gopen = 0.2f + 0.7f * U(DFX_GATE, 1), gfloor = 1.0f - 0.98f * U(DFX_GATE, 2);
        float gsm = 1.0f - fm_expf(-1.0f / (0.0005f * pow2(4.3f * U(DFX_GATE, 3)) * SR));
        if (aLP > 0.0f)      /* 7 kHz down to the knob's cutoff (200 Hz .. 12.8 kHz, kept under 7 kHz) */
            f_lp = svf_f(7000.0f * fm_expf(aLP * fm_logf(fm_minf(200.0f * pow2(6.0f * U(DFX_LOWPASS, 0)), 7000.0f) / 7000.0f)));
        if (aHP > 0.0f)      /* 20 Hz up to the knob's cutoff (100 Hz .. 3.2 kHz) */
            f_hp = svf_f(20.0f * fm_expf(aHP * fm_logf((100.0f * pow2(5.0f * U(DFX_HIGHPASS, 0))) / 20.0f)));
        if (aSW > 0.0f) {    /* a low-pass sweeping 200 Hz up to the range knob (600 Hz .. 6 kHz), two bars a turn */
            float fhi = 600.0f * pow2(3.3f * U(DFX_SWEEP, 0)), u;
            sw_ph += (float)n * pow2((U(DFX_SWEEP, 2) - 0.5f) * 4.0f) / (32.0f * s16_len);
            sw_ph -= (float)(int)sw_ph;
            u = 0.5f - 0.5f * fm_cosf(FM_TWO_PI * sw_ph);
            sf = svf_f(200.0f * fm_expf(u * fm_logf(fhi / 200.0f)));
            sq = 1.8f - 1.65f * U(DFX_SWEEP, 1);
            swmix = U(DFX_SWEEP, 3);
        }
        if (aPH > 0.0f) {    /* six all-passes a side, the sides a quarter turn apart, swept over the depth knob */
            float fhi = fm_minf(250.0f * pow2(1.0f + 4.3f * U(DFX_PHASER, 1)), 5000.0f);
            phs_ph += (float)n * 0.15f * pow2(4.5f * U(DFX_PHASER, 0)) / SR;
            phs_ph -= (float)(int)phs_ph;
            for (c = 0; c < 2; c++) {
                float ph = phs_ph + 0.25f * (float)c, u, fc, wv;
                ph -= (float)(int)ph;
                u = 0.5f - 0.5f * fm_cosf(FM_TWO_PI * ph);
                fc = 200.0f * fm_expf(u * fm_logf(fhi / 200.0f));
                wv = fm_tanf(3.14159265f * fc / SR);
                pa[c] = (1.0f - wv) / (1.0f + wv);
            }
            pfb = 0.90f * U(DFX_PHASER, 2);
            pmix = U(DFX_PHASER, 3);
        }
        for (i = 0; i < (int)n; i++) {
            float *ch[2];
            float g = 1.0f, rg = g0 + (g1 - g0) * ((float)i / (float)n);
            ch[0] = &l[i];
            ch[1] = &r[i];
            if (aGT > 0.0f) {
                float tg = (float)gate_n < gopen * gperiod ? 1.0f : gfloor;
                gate_g += (tg - gate_g) * gsm;
                g = 1.0f - aGT * (1.0f - gate_g);
                gate_n++;
                if ((float)gate_n >= gperiod) gate_n = (uint32_t)((float)gate_n - gperiod);
            }
            for (c = 0; c < 2; c++) {
                float x = *ch[c];
                if (f_lp > 0.0f) {
                    float y = svf_step(lp_s[c], x, f_lp, kq_lp, 0);
                    x += lpmix * (y - x);
                }
                if (f_hp > 0.0f) {
                    float y = svf_step(hp_s[c], x, f_hp, kq_hp, 1);
                    x += hpmix * (y - x);
                }
                if (sf > 0.0f) {
                    sv_low[c] = fm_flush(sv_low[c] + sf * sv_band[c]);
                    {
                        float high = x - sv_low[c] - sq * sv_band[c];
                        sv_band[c] = fm_flush(sv_band[c] + sf * high);
                    }
                    x += aSW * swmix * (sv_low[c] - x);
                    x = fm_clampf(x, -1.5f, 1.5f);
                }
                if (pa[c] != 0.0f) {
                    float in = x + pfb * ph_fb[c], y = in;
                    int s;
                    for (s = 0; s < 6; s++) {
                        float o = pa[c] * y + ph_z[c][s];
                        ph_z[c][s] = fm_flush(y - pa[c] * o);
                        y = o;
                    }
                    ph_fb[c] = fm_flush(y);
                    x += aPH * pmix * 0.5f * (y - x);
                    x = fm_clampf(x, -1.5f, 1.5f);
                }
                if (aCR > 0.0f) {                         /* a sample held every cr_hold samples, cut to cr_L steps */
                    if (c == 0) cr_n++;
                    if ((float)(cr_n % (uint32_t)cr_hold) < 1.0f) {
                        float v = fm_clampf(x * cr_drv, -1.0f, 1.0f) * cr_L;
                        cr_s[c] = (float)(int)(v + (v >= 0.0f ? 0.5f : -0.5f)) / cr_L;
                    }
                    x += aCR * cr_mix * (cr_s[c] - x);
                }
                *ch[c] = x * g * rg;
            }
        }
    }
}
