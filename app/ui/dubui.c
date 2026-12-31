/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DUB/VNL's panel: the FX mode, the LFO mode (the DUB siren), the REC mode (the pedalboard), the DUB delay and reverb
   keys, the noise key. Part of the unity build (app.c includes it after nav.c, render.c and the command queue); nav.c
   calls dubui_key, dubui_button and dubui_press first, and each returns 1 when it took the control.

   ENV  the Mixer (it was FX's in VNL-1)
   FX   the FX mode: eighteen effects played on the keys while held; hold one and K1-K4 shape it
   LFO  the DUB siren: six black keys play its waveforms; SELECT turns its four pages, K1-K4 their values
   ENV, then SELECT past the second page: the SENDS screen: SELECT picks a part, K1 its send into VNL-1's own chain, K2 its
        send into the DUB delay and reverb
   REC  held 0.6 s: the pedalboard, the chain's stages as pedals, the first ten white keys switch them; K1-K4 on the DUB
        pedals. A tap of REC is VNL-1's own (the Saved list)
   G# (any screen)  the DUB delay on / off; A# the DUB reverb. Held 0.5 s: the knobs go to it
   D (any screen)   the noise (the bed) muted / back
   The top white key (VNL-1's held stutter, G5) does nothing outside the FX mode: the FX mode's STUTTER is better. */
#include "fastmath.h"
#define DU_LONG_MS 500u
#define DU_REC_LONG_MS 600u                  /* REC held this long opens the pedalboard */
enum { DU_DELAY_KEY = 3, DU_REVERB_KEY = 5, DU_NOISE_KEY = 9, DU_TOP_KEY = 26 };
enum { DU_FOCUS_NONE, DU_FOCUS_DELAY, DU_FOCUS_REVERB };
enum { DU_PEDALS = 10 };                /* the eight stages (PD_*), then the DUB delay and the DUB reverb */

static uint8_t du_fx, du_lfo, du_rec;   /* the three modes, one at a time */
static uint8_t du_focus;                /* who has the knobs */
static uint8_t du_noise;                /* the noise key's mute */
static uint8_t du_page;                 /* the siren's page */
static uint8_t du_pedal;                /* the pedalboard's selected pedal */
static uint8_t du_snd, du_snd_part;     /* the mixer's sends screen (ENV's third page), the part selected there */
static uint32_t du_t[UI_KEYS];          /* when G# / A# went down */
static uint32_t du_rec_t;               /* when REC went down */
static uint8_t du_rec_eat;              /* REC's let-go to swallow after it left the pedalboard */
static uint32_t du_keys;                /* effect keys down (bit key) */
static uint32_t du_aim;                 /* mixer keys taken as a bus aim (bit key) */
static int du_last = -1;                /* the effect pressed last and still held: the knobs shape it */
static uint32_t du_sig = 1, du_last_id = 0xFFFFFFFFu;

/* the effect each key plays in the FX mode, plus one (0: none) */
static const int8_t DU_KEYFX[UI_KEYS] = {
    [8] = DFX_PHASER + 1, [10] = DFX_GATE + 1, [11] = DFX_THROW + 1, [12] = DFX_TIME + 1, [13] = DFX_DROP + 1,
    [14] = DFX_SWELL + 1, [15] = DFX_STUTTER + 1, [16] = DFX_REVERB + 1, [17] = DFX_ROLL + 1, [18] = DFX_WASH + 1,
    [19] = DFX_FREEZE + 1, [20] = DFX_TAPESTOP + 1, [21] = DFX_LOWPASS + 1, [22] = DFX_CRUSH + 1,
    [23] = DFX_HIGHPASS + 1, [24] = DFX_SWEEP + 1, [25] = DFX_REVERSE + 1, [26] = DFX_SIREN + 1};
/* the siren's waveform each key plays in the LFO mode, plus one: F#, G#, A# of the middle group, C#, D#, F# of the top */
static const int8_t DU_KEYWAVE[UI_KEYS] = {[13] = SIW_SINE + 1, [15] = SIW_SQUARE + 1, [17] = SIW_TRIANGLE + 1,
                                           [20] = SIW_SAW + 1, [22] = SIW_ISAW + 1, [25] = SIW_NOISE + 1};
/* the white-noise risers' kind each key plays in the LFO mode, plus one: the top C D E F, 2, 4, 8, 16 beats */
static const int8_t DU_KEYRISER[UI_KEYS] = {[19] = 1, [21] = 2, [23] = 3, [24] = 4};
static uint8_t du_ri_key;               /* the riser key pressed last (it blinks while its riser sounds) */
/* the first ten white keys (F G A B C D E F G A) are the pedals, left to right */
static const int8_t DU_PEDALKEY[DU_PEDALS] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16};
static const char *const DU_PEDAL_NAME[DU_PEDALS] = {"NOISE", "FILTERS", "MUD", "COMP", "GLUE", "CHORUS", "DELAY", "REVERB",
                                                     "DUB DLY", "DUB REV"};

/* the mixer keys (F G A B C) as role bits */
static unsigned du_roles_of(int key)
{
    switch (key) {
    case 0: return 1u << V_KICK;
    case 2: return 1u << V_BASS;
    case 4: return 1u << V_CHORD;
    case 6: return 1u << V_LEAD | 1u << V_CANDY;
    case 7: return 1u << V_PAD;
    default: return 0u;
    }
}
static unsigned du_roles_all(void)
{
    unsigned r = 0;
    int k;
    for (k = 0; k < UI_KEYS; k++)
        if (du_aim >> k & 1u) r |= du_roles_of(k);
    return r;
}

static int du_itoa(char *d, int v)
{
    char t[12];
    int n = 0, k = 0;
    if (v < 0) { d[k++] = '-'; v = -v; }
    do t[n++] = (char)('0' + v % 10); while (v /= 10);
    while (n) d[k++] = t[--n];
    d[k] = 0;
    return k;
}
static void du_cat(char *d, const char *s, int max)
{
    int k = 0;
    while (d[k]) k++;
    while (*s && k < max - 1) d[k++] = *s++;
    d[k] = 0;
}

static void du_release_all(void)
{
    int fx;
    int drop = dubfx_held() >> DFX_DROP & 1;
    for (fx = 0; fx < DFX_N; fx++)
        dubfx_hold(fx, 0);
    dubfx_siren_key(-1, 0);
    du_keys = du_aim = 0;
    du_last = -1;
    dubfx_aim(0);
    if (drop) post(C_DUB, 0, 0);
}

/* the modes: one at a time; leaving the FX mode lets every effect go, leaving the LFO mode the siren */
static void du_modes(int fx, int lfo, int rec)
{
    if (du_fx && !fx) du_release_all();
    if (du_lfo && !lfo) dubfx_siren_key(-1, 0);
    du_fx = (uint8_t)fx;
    du_lfo = (uint8_t)lfo;
    du_rec = (uint8_t)rec;
    du_snd = 0;
    du_last_id = 0xFFFFFFFFu;            /* (drawn in full on entering) */
}
static void du_set_fx(ui_nav_t *n, int on) { (void)n; du_modes(on, 0, 0); }

/* a tap on G# / A#: on / off; held: the knobs to it (on, if it was off) */
static void du_tap(ui_nav_t *n, int which, int lng)
{
    int on = which == DU_FOCUS_DELAY ? dubfx_delay_is_on() : dubfx_reverb_is_on();
    const char *name = which == DU_FOCUS_DELAY ? "DUB DELAY" : "DUB REVERB";
    if (lng && on) {
        du_focus = (uint8_t)which;
        say(n, name, "KNOBS");
        return;
    }
    on = !on;
    if (which == DU_FOCUS_DELAY) dubfx_delay(on); else dubfx_reverb(on);
    if (on) du_focus = (uint8_t)which;
    else if (du_focus == which)
        du_focus = (uint8_t)(which == DU_FOCUS_DELAY ? (dubfx_reverb_is_on() ? DU_FOCUS_REVERB : DU_FOCUS_NONE)
                                                     : (dubfx_delay_is_on() ? DU_FOCUS_DELAY : DU_FOCUS_NONE));
    say(n, name, on ? "ON" : "OFF");
}

static int du_key_is_mute(ui_nav_t *n, int key)
{
    int ai = ui_control(nav_screen(n), UI_CTL_KEY(key));
    return ai && UI_ACTIONS[ai].kind == UA_MUTE;
}

static int du_pedal_on(int p)
{
    if (p == 0) return !du_noise;
    if (p == 8) return dubfx_delay_is_on();
    if (p == 9) return dubfx_reverb_is_on();
    return dubfx_pedal_is_on(p);
}

/* a pedal switched: the stages are the engine's own bypasses (app.c's ab_apply), the noise the noise key's mute */
static void du_pedal_toggle(ui_nav_t *n, int p)
{
    int on = !du_pedal_on(p);
    if (p == 0) {
        du_noise = (uint8_t)!on;
        post(C_DUB, 1, du_noise);
    } else if (p == 8) {
        dubfx_delay(on);
        if (on) du_focus = DU_FOCUS_DELAY;
        else if (du_focus == DU_FOCUS_DELAY) du_focus = (uint8_t)(dubfx_reverb_is_on() ? DU_FOCUS_REVERB : DU_FOCUS_NONE);
    } else if (p == 9) {
        dubfx_reverb(on);
        if (on) du_focus = DU_FOCUS_REVERB;
        else if (du_focus == DU_FOCUS_REVERB) du_focus = (uint8_t)(dubfx_delay_is_on() ? DU_FOCUS_DELAY : DU_FOCUS_NONE);
    } else {
        dubfx_pedal_set(p, on);
        post(C_DUB, 2, 0);
    }
    say(n, DU_PEDAL_NAME[p], on ? "ON" : "BYPASS");
}

/* UniPorno: the home screen's macros. A mixer key (F G A B C: drums, bass, keys, lead, pad) held while K1 or K2 turns aims the
   knob at that part alone; a tap (let go with no knob turned) mutes as ever (it acts on release here, so a hold is free to steer) */
static uint32_t du_mk, du_mk_used;      /* the mixer keys down (bit key), and those a knob turned under */
static uint8_t du_pass;                 /* the tap handed on to the navigator (its own ui_key, below) */
static int16_t du_cplx = -1;            /* K3: the song's motion as turned here (-1: read it) */
static uint32_t du_cplx_seed;

static unsigned du_mk_roles(void)
{
    unsigned r = 0;
    int k;
    for (k = 0; k < UI_KEYS; k++)
        if (du_mk >> k & 1u) r |= du_roles_of(k);
    return r;
}

/* what a knob turned shows on the home and the Parts screens: for a couple of seconds, a line of what moved (the part, the
   name, the value) over four columns of name, value and bar: the four macros, or an effect held's own four values */
static char du_ov_head[28], du_ov_lab[4][10];
static uint8_t du_ov_val[4], du_ov_k, du_ov_on;
static uint32_t du_ov_t;

static void du_ov_dirty_rows(void);
static void du_ov_macros(ui_nav_t *n, int k, const char *h, const char *t)
{
    static const char *const LB[4] = {"CUTOFF", "RESO", "COMPLEX", "WORLD"};
    int i;
    du_ov_head[0] = 0;
    du_cat(du_ov_head, h, (int)sizeof du_ov_head);
    du_cat(du_ov_head, "  ", (int)sizeof du_ov_head);
    du_cat(du_ov_head, t, (int)sizeof du_ov_head);
    for (i = 0; i < 4; i++) {
        du_ov_lab[i][0] = 0;
        du_cat(du_ov_lab[i], LB[i], (int)sizeof du_ov_lab[i]);
        du_ov_val[i] = (uint8_t)(i == 2 ? (n->live ? groove_cplx(&n->live->roll) : 50) : dubfx_macro_val(i));
    }
    du_ov_k = (uint8_t)k;
    du_ov_t = plat_ms();
    if (!du_ov_t) du_ov_t = 1;
}
static void du_ov_fx(int fx, int k, const char *head, const char *t)
{
    int i;
    du_ov_head[0] = 0;
    du_cat(du_ov_head, head, (int)sizeof du_ov_head);
    du_cat(du_ov_head, "  ", (int)sizeof du_ov_head);
    du_cat(du_ov_head, t, (int)sizeof du_ov_head);
    for (i = 0; i < 4; i++) {
        const char *nm = dubfx_shape_name(fx, i);
        du_ov_lab[i][0] = 0;
        du_cat(du_ov_lab[i], nm ? nm : "-", (int)sizeof du_ov_lab[i]);
        du_ov_val[i] = (uint8_t)(nm ? dubfx_shape_val(fx, i) : 0);
    }
    du_ov_k = (uint8_t)k;
    du_ov_t = plat_ms();
    if (!du_ov_t) du_ov_t = 1;
}

static void du_macro(ui_nav_t *n, int k, int detents)
{
    static const char *const NM[4] = {"CUTOFF", "RESONANCE", "COMPLEXITY", "WORLD"};
    unsigned roles = k < 2 ? du_mk_roles() : 0u;
    char t[UI_MSG], h[UI_MSG];
    int v;
    h[0] = 0;
    if (roles) {
        du_mk_used |= du_mk;
        du_cat(h, roles >> V_KICK & 1u ? "DRUMS " : roles >> V_BASS & 1u ? "BASS " : roles >> V_CHORD & 1u ? "KEYS " :
                  roles >> V_LEAD & 1u ? "LEAD " : "PAD ", UI_MSG);
    }
    du_cat(h, NM[k], UI_MSG);
    if (k == 2) {                                               /* complexity: the song's motion, 6 a detent */
        v = (n->live ? groove_cplx(&n->live->roll) : 50) + detents * 5;
        v = v < 0 ? 0 : v > 100 ? 100 : v;
        groove_set_cplx(v);                                     /* (live: the drums' ghost notes and hats, now) */
    } else
        v = dubfx_macro_turn(k, detents, roles);
    t[0] = 0;
    du_itoa(t, v);
    du_cat(t, " %", UI_MSG);
    say(n, h, t);
    du_ov_macros(n, k, h, t);
}

static int dubui_key(ui_nav_t *n, int key, int down, uint32_t ms)
{
    int fxk;
    if (key < 0 || key >= UI_KEYS) return 0;
    n->now = ms;
    if (du_rec) {                                               /* the pedalboard: the first ten white keys are its pedals */
        int p;
        for (p = 0; p < DU_PEDALS; p++)
            if (DU_PEDALKEY[p] == key) {
                if (down) {
                    du_pedal = (uint8_t)p;
                    du_pedal_toggle(n, p);
                }
                return 1;
            }
    }
    if (du_lfo && DU_KEYWAVE[key]) {                            /* the siren: a waveform while its key is held */
        dubfx_siren_key(DU_KEYWAVE[key] - 1, down);
        if (down) say(n, "DUB SIREN", SIW_NAME[DU_KEYWAVE[key] - 1]);
        return 1;
    }
    if (du_lfo && DU_KEYRISER[key]) {                           /* a riser a press (its let-go does nothing) */
        static const char *const RN[4] = {"RISER 2 BEATS", "RISER 4 BEATS", "RISER 8 BEATS", "RISER 16 BEATS"};
        if (down) {
            dubfx_riser(DU_KEYRISER[key] - 1);
            du_ri_key = (uint8_t)key;
            say(n, "DUB SIREN", RN[DU_KEYRISER[key] - 1]);
        }
        return 1;
    }
    if (key == DU_TOP_KEY && !du_fx) return 1;                  /* VNL-1's held stutter: out of the way (FX has STUTTER) */
    if (key == DU_DELAY_KEY || key == DU_REVERB_KEY) {          /* any screen */
        if (down) du_t[key] = ms;
        else du_tap(n, key == DU_DELAY_KEY ? DU_FOCUS_DELAY : DU_FOCUS_REVERB, ms - du_t[key] >= DU_LONG_MS);
        return 1;
    }
    if (key == DU_NOISE_KEY && nav_id(n) != US_SECTIONS) {      /* any screen but the Sections' (its keys jump) */
        if (down) {
            du_noise ^= 1u;
            post(C_DUB, 1, du_noise);
            say(n, "NOISE", du_noise ? "OFF" : "ON");
        }
        return 1;
    }
    if (!du_pass && nav_id(n) == US_NOW && !du_fx && !du_lfo && !du_rec && !du_snd && du_roles_of(key) && du_key_is_mute(n, key)) {
        if (down) {                                             /* (a hold steers the macros for this part; a tap mutes on release) */
            du_mk |= 1u << key;
            du_mk_used &= ~(1u << key);
        } else {
            int tap = !(du_mk_used >> key & 1u) && (du_mk >> key & 1u);
            du_mk &= ~(1u << key);
            du_mk_used &= ~(1u << key);
            if (tap) {
                du_pass = 1;
                ui_key(n, key, 1, ms);
                ui_key(n, key, 0, ms);
                du_pass = 0;
            }
        }
        return 1;
    }
    if (!du_fx && nav_id(n) != US_MIXER && !(du_keys >> key & 1u)) return 0;   /* (UniPorno: the Parts screen has the effects' keys; one held when the screen changed is let go) */
    if (du_roles_of(key)) {                                     /* a mixer key */
        if (down) {
            if (du_keys) {                                      /* an effect held: this key aims it */
                du_aim |= 1u << key;
                dubfx_aim(du_roles_all());
                return 1;
            }
            return du_key_is_mute(n, key) ? 0 : 1;              /* (not on the Sections' screen: no jump from here) */
        }
        if (du_aim >> key & 1u) {
            du_aim &= ~(1u << key);
            dubfx_aim(du_roles_all());
            return 1;
        }
        return 0;
    }
    fxk = DU_KEYFX[key];
    if (fxk) {
        int fx = fxk - 1;
        if (down) {
            du_keys |= 1u << key;
            du_last = fx;
        } else {
            int h = dubfx_held() & ~(1 << fx), b;
            du_keys &= ~(1u << key);
            if (du_last == fx) {                                /* the knobs go to another still held, if any */
                du_last = -1;
                for (b = DFX_N - 1; b >= 0; b--)
                    if (h >> b & 1) { du_last = b; break; }
            }
        }
        dubfx_hold(fx, down);
        if (fx == DFX_SIREN) dubfx_siren_key(-1, down);         /* (the waveform it last had in the LFO mode) */
        if (fx == DFX_DROP) post(C_DUB, 0, 0);
        return 1;
    }
    return 0;
}

static int dubui_button(ui_nav_t *n, int button, int down, uint32_t ms)
{
    n->now = ms;
    if (button == B_FX) {                                       /* the FX mode */
        if (down) du_modes(!du_fx, 0, 0);
        return 1;
    }
    if (button == B_LFO) {                                      /* the DUB siren */
        if (down) du_modes(0, !du_lfo, 0);
        return 1;
    }
    if (button == B_REC) {                                      /* the pedalboard: REC held; a tap is VNL-1's Saved list */
        if (du_rec) {                                           /* in it, REC leaves it */
            if (down) {
                du_modes(0, 0, 0);
                du_rec_eat = 1;
            }
            return 1;
        }
        if (!down && du_rec_eat) {                              /* (the let-go of the press that left it) */
            du_rec_eat = 0;
            return 1;
        }
        if (down) {
            du_rec_t = ms;
        } else if (ms - du_rec_t >= DU_REC_LONG_MS) {
            du_modes(0, 0, 1);
        } else {                                                /* a tap: what REC always did, down and up in one */
            hold(n, UI_KEYS + B_REC, UI_CTL_BUTTON(B_REC), 1, ms);
            hold(n, UI_KEYS + B_REC, UI_CTL_BUTTON(B_REC), 0, ms);
        }
        return 1;
    }
    if (button == B_ENV) {                                      /* the Mixer: what FX did in VNL-1 */
        if (down) du_modes(0, 0, 0);
        hold(n, UI_KEYS + B_FX, UI_CTL_BUTTON(B_FX), down, ms);
        return 1;
    }
    if (down && (du_fx || du_lfo || du_rec) &&
        (button == B_HOME || button == B_SEL || button == B_ARP || button == B_GLO || button == B_EDIT))
        du_modes(0, 0, 0);                                      /* a way out: the screen it asks for follows */
    return 0;
}

static const char *const DU_DL_NAME[4] = {"DLY TIME", "DLY FEEDBACK", "DLY TONE", "DLY SEND"};
static const char *const DU_RV_NAME[4] = {"REV DECAY", "REV DAMPING", "REV SEND", "REV LEVEL"};

static void du_dub_knob(ui_nav_t *n, int which, int k, int detents)
{
    char t[UI_MSG];
    t[0] = 0;
    if (which == DU_FOCUS_DELAY) {
        dubfx_delay_knob(k, detents);
        if (k == 0) {   /* the time in ms: 60 ms * 2^(4.17 p / 100) */
            du_itoa(t, (int)(60.0f * fm_exp2f(4.17f * (float)dubfx_delay_val(0) / 100.0f)));
            du_cat(t, " MS", UI_MSG);
        } else {
            du_itoa(t, dubfx_delay_val(k));
            du_cat(t, k == 1 ? " %" : "", UI_MSG);
        }
        say(n, DU_DL_NAME[k], t);
    } else {
        dubfx_reverb_knob(k, detents);
        du_itoa(t, dubfx_reverb_val(k));
        say(n, DU_RV_NAME[k], t);
    }
}

/* the screens whose own K1-K4 are their point (a part's parameters, the mixer's levels, the settings): the DUB focus leaves them */
static int du_screen_owns_knobs(int id)
{
    switch (id) {
    case US_LEVELS: case US_LEVELS_KNOBS: case US_LEVELS_KNOBS2: case US_PREFS: case US_P_BASS: case US_P_COMP:
    case US_P_COMP_MORE: case US_P_DRUMS: case US_P_DRUMS_MORE: case US_P_LEAD: case US_P_LEAD_MORE: case US_P_PAD:
    case US_P_SONG: case US_P_SONG3: case US_P_SONG_MORE: case US_P_TEXTURE:
        return 1;
    default:
        return 0;
    }
}

static int dubui_press(ui_nav_t *n, int control, int detents)
{
    int k = control - UI_CTL_KNOB(0);
    char t[UI_MSG], head[UI_MSG];
    int parts;
    if (du_snd && nav_id(n) != US_LEVELS_KNOBS2) du_snd = 0;   /* (the sends page belongs to its screen: left by any way, the knobs are the screen's again) */
    if (du_mk && nav_id(n) != US_NOW) du_mk = du_mk_used = 0;
    parts = nav_id(n) == US_MIXER && !du_fx && !du_lfo && !du_rec && !du_snd;   /* (UniPorno: the Parts screen has the effects' keys, and the macros) */
    if (k >= 0 && k <= 3 && detents && ((nav_id(n) == US_NOW && !du_fx && !du_lfo && !du_rec && !du_snd) || (parts && du_last < 0))) {   /* UniPorno's macros */
        du_macro(n, k, detents);
        return 1;
    }
    if (control == UI_CTL_ENCODER(EN_SELECT) && detents && !du_snd && !du_fx && !du_lfo && !du_rec &&
        nav_id(n) == US_LEVELS_KNOBS2 && detents > 0) {         /* the mixer's second page, SELECT on: the sends */
        du_modes(0, 0, 0);
        du_snd = 1;
        du_snd_part = 0;
        say(n, "SENDS", "DRUMS");
        return 1;
    }
    if (du_snd && control == UI_CTL_ENCODER(EN_SELECT) && detents) {   /* SELECT: the part; back past the first */
        static const char *const PN[DS_NS] = {"DRUMS", "BASS", "KEYS", "LEAD", "PAD", "RISER"};
        if (detents < 0 && du_snd_part == 0) {
            du_snd = 0;
            du_last_id = 0xFFFFFFFFu;
            return 1;
        }
        du_snd_part = (uint8_t)(detents > 0 ? (du_snd_part + 1 < DS_NS ? du_snd_part + 1 : DS_NS - 1) : du_snd_part - 1);
        du_last_id = 0xFFFFFFFFu;
        say(n, "SENDS", PN[du_snd_part]);
        return 1;
    }
    if (du_snd && control >= UI_CTL_KNOB(0) && control <= UI_CTL_KNOB(3) && detents) {   /* K1: the chain, K2: the DUB */
        static const char *const PN[DS_NS] = {"DRUMS", "BASS", "KEYS", "LEAD", "PAD", "RISER"};
        int k0 = control - UI_CTL_KNOB(0);
        char t0[UI_MSG], h0[UI_MSG];
        t0[0] = h0[0] = 0;
        if (k0 > 2) { say(n, "SENDS", "K1 FX  K2 DELAY  K3 REVERB"); return 1; }
        dubfx_send_knob(du_snd_part, k0, detents);
        du_itoa(t0, dubfx_send_val(du_snd_part, k0) * 2);
        du_cat(t0, " %", UI_MSG);
        du_cat(h0, PN[du_snd_part], UI_MSG);
        du_cat(h0, k0 == 2 ? " DUB REVERB SEND" : k0 ? " DUB DELAY SEND" : du_snd_part == DS_RISER ? " LEVEL" : " FX SEND", UI_MSG);
        say(n, h0, t0);
        du_last_id = 0xFFFFFFFFu;
        return 1;
    }
    if (control == UI_CTL_ENCODER(EN_SELECT) && detents && (du_lfo || du_rec)) {   /* SELECT: the siren's page, the pedal */
        if (du_lfo) {
            du_page = (uint8_t)((du_page + SIP_N + (detents > 0 ? 1 : SIP_N - 1)) % SIP_N);
            say(n, "DUB SIREN", SIP_NAME[du_page]);
        } else {
            du_pedal = (uint8_t)((du_pedal + DU_PEDALS + (detents > 0 ? 1 : DU_PEDALS - 1)) % DU_PEDALS);
            say(n, DU_PEDAL_NAME[du_pedal], du_pedal_on(du_pedal) ? "ON" : "BYPASS");
        }
        du_last_id = 0xFFFFFFFFu;
        return 1;
    }
    if (k < 0 || k > 3 || !detents) return 0;
    t[0] = head[0] = 0;
    if (du_lfo) {                                               /* the siren's four values of the page */
        const char *lb = dubfx_siren_label(du_page, k);
        if (!lb) { say(n, "DUB SIREN", "NOT USED"); return 1; }
        dubfx_siren_knob(du_page, k, detents);
        dubfx_siren_text(du_page, k, t, UI_MSG);
        say(n, lb, t);
        return 1;
    }
    if (du_rec) {                                               /* the selected pedal's values */
        if (du_pedal == 8 || du_pedal == 9) {
            du_dub_knob(n, du_pedal == 8 ? DU_FOCUS_DELAY : DU_FOCUS_REVERB, k, detents);
        } else if (du_pedal == 0 && k == 0) {                   /* the noise pedal: the mixer's texture level, -12..+6 dB */
            int db = ui_e_level_get(UI_PART_TEXTURE) + detents;
            db = db < -12 ? -12 : db > 6 ? 6 : db;
            ui_e_level(UI_PART_TEXTURE, db);
            du_itoa(t, db);
            du_cat(t, " DB", UI_MSG);
            say(n, "NOISE LEVEL", t);
        } else if (dubfx_pedal_label(du_pedal, k)) {            /* chorus depth; delay and reverb as the chain has them */
            dubfx_pedal_knob(du_pedal, k, detents);
            du_itoa(t, dubfx_pedal_val(du_pedal, k) * 2);       /* (100 % the chain's own) */
            du_cat(t, " %", UI_MSG);
            du_cat(head, DU_PEDAL_NAME[du_pedal], UI_MSG);
            du_cat(head, " ", UI_MSG);
            du_cat(head, dubfx_pedal_label(du_pedal, k), UI_MSG);
            say(n, head, t);
        } else
            say(n, DU_PEDAL_NAME[du_pedal], "NO KNOB HERE");
        return 1;
    }
    if ((du_fx || parts) && du_last >= 0) {                     /* an effect held: its own four values */
        const char *nm = dubfx_shape_name(du_last, k);
        du_cat(head, DFX_NAME[du_last], UI_MSG);
        du_cat(head, " ", UI_MSG);
        if (!nm) {
            du_cat(head, "-", UI_MSG);
            say(n, head, "NOT USED");
            return 1;
        }
        dubfx_shape(du_last, k, detents);
        du_cat(head, nm, UI_MSG);
        dubfx_shape_text(du_last, k, t, UI_MSG);
        if (du_last == DFX_DROP) post(C_DUB, 0, 0);
        say(n, head, t);
        if (parts) du_ov_fx(du_last, k, DFX_NAME[du_last], t);
        return 1;
    }
    if (du_screen_owns_knobs(nav_id(n)) && !du_fx) return 0;    /* (on those screens the knobs are the screen's, a DUB on or not) */
    if (du_focus == DU_FOCUS_DELAY && dubfx_delay_is_on()) { du_dub_knob(n, DU_FOCUS_DELAY, k, detents); return 1; }
    if (du_focus == DU_FOCUS_REVERB && dubfx_reverb_is_on()) { du_dub_knob(n, DU_FOCUS_REVERB, k, detents); return 1; }
    if (du_fx) {                                                /* nothing held: a hint, the knobs left alone */
        say(n, "HOLD AN EFFECT", "K1-K4 SHAPE IT");
        return 1;
    }
    return 0;
}

static int dubui_active(void) { return du_fx || du_lfo || du_rec || du_snd; }

/* the lights: G# and A# while their DUB is on, D while the noise plays; in the FX mode FX's button and the effect keys (the
   ones held blink); in the LFO mode LFO's button and the six waveform keys; in the REC mode REC's button and the pedals' keys */
static void dubui_lights(uint32_t *on, uint32_t *blink, uint32_t *btn, int sections)
{
    int k;
    if (dubfx_delay_is_on()) *on |= 1u << DU_DELAY_KEY;
    if (dubfx_reverb_is_on()) *on |= 1u << DU_REVERB_KEY;
    if (!du_noise && !sections) *on |= 1u << DU_NOISE_KEY;
    if (!du_fx) *on &= ~(1u << DU_TOP_KEY);                     /* (VNL-1's stutter key is out of the way) */
    if (du_fx) {
        *btn |= 1u << B_FX;
        for (k = 0; k < UI_KEYS; k++)
            if (DU_KEYFX[k]) {
                *on |= 1u << k;
                if (du_keys >> k & 1u) *blink |= 1u << k;
            }
    }
    if (du_lfo) {
        *btn |= 1u << B_LFO;
        for (k = 0; k < UI_KEYS; k++) {
            if (DU_KEYWAVE[k]) {
                *on |= 1u << k;
                if (DU_KEYWAVE[k] - 1 == dubfx_siren_wave() && (dubfx_siren_active() && !dubfx_riser_active())) *blink |= 1u << k;
            }
            if (DU_KEYRISER[k]) {
                *on |= 1u << k;
                if (k == du_ri_key && dubfx_riser_active()) *blink |= 1u << k;
            }
        }
    }
    if (du_rec) {
        *btn |= 1u << B_REC;
        for (k = 0; k < DU_PEDALS; k++)
            if (du_pedal_on(k)) *on |= 1u << DU_PEDALKEY[k];
            else *on &= ~(1u << DU_PEDALKEY[k]);
    }
}

/* ------------------------------------------------------------------------------------------------ the screens --- */
#define DU_COLS 5
/* the effects in the order of their keys, left to right (UniPorno: it was the effects' own order) */
static const uint8_t DU_GRID[18] = {DFX_PHASER, DFX_GATE, DFX_THROW, DFX_TIME, DFX_DROP, DFX_SWELL, DFX_STUTTER,
                                    DFX_REVERB, DFX_ROLL, DFX_WASH, DFX_FREEZE, DFX_TAPESTOP, DFX_LOWPASS, DFX_CRUSH,
                                    DFX_HIGHPASS, DFX_SWEEP, DFX_REVERSE, DFX_SIREN};

static void du_text_c(int32_t cx, int32_t y, const felucca_font_t *f, const char *s, uint16_t c)
{
    cv_text(cx - text_w(f, s) / 2, y, f, s, c);
}

static const char *du_target(char *t)
{
    unsigned r = du_roles_all();
    t[0] = 0;
    if (!r) { du_cat(t, "MASTER", 24); return t; }
    if (r >> V_KICK & 1u) du_cat(t, "DRUMS ", 24);
    if (r >> V_BASS & 1u) du_cat(t, "BASS ", 24);
    if (r >> V_CHORD & 1u) du_cat(t, "KEYS ", 24);
    if (r >> V_LEAD & 1u) du_cat(t, "LEAD ", 24);
    if (r >> V_PAD & 1u) du_cat(t, "PAD ", 24);
    return t;
}

static uint32_t du_signature(const ui_nav_t *n)
{
    uint32_t h = 2166136261u, v[56];
    int i, c = 0;
    v[c++] = (uint32_t)dubfx_held();
    v[c++] = du_roles_all();
    v[c++] = (uint32_t)(dubfx_delay_is_on() | dubfx_reverb_is_on() << 1 | du_focus << 2 | (uint32_t)(du_last + 1) << 4 |
                        du_fx << 10 | du_lfo << 11 | du_rec << 12 | du_page << 13 | du_pedal << 16 | du_noise << 20);
    for (i = 0; i < 4; i++) {
        v[c++] = (uint32_t)dubfx_delay_val(i);
        v[c++] = (uint32_t)dubfx_reverb_val(i);
        v[c++] = (uint32_t)(du_last >= 0 ? dubfx_shape_val(du_last, i) : 0);
        v[c++] = (uint32_t)dubfx_siren_val(du_page, i);
    }
    for (i = 0; i < PD_N; i++) v[c++] = (uint32_t)dubfx_pedal_is_on(i);
    v[c++] = (uint32_t)(dubfx_pedal_val(du_pedal, 0) | dubfx_pedal_val(du_pedal, 1) << 8 | dubfx_pedal_val(du_pedal, 2) << 16);
    v[c++] = (uint32_t)(dubfx_siren_wave() | dubfx_siren_active() << 4 | du_snd << 5 | du_snd_part << 6);
    for (i = 0; i < DS_N; i++) v[c++] = (uint32_t)(dubfx_send_val(i, 0) | dubfx_send_val(i, 1) << 8);
    v[c++] = n->msg_until && n->now < n->msg_until ? n->msg_until : 0u;
    for (i = 0; i < c; i++)
        h = (h ^ v[i]) * 16777619u;
    return h;
}

/* a band of four labelled values (title, state word) */
static void du_draw_four(int y0, int h, const char *title, const char *state, int lit, int focus,
                         const char *(*lab)(int), void (*txt)(int, char *))
{
    int i;
    char t[16];
    uint16_t c = lit ? UI_COLORS[UC_HI] : UI_COLORS[UC_DIM];
    cv_begin(240, (uint32_t)h, UI_COLORS[UC_BLACK]);
    cv_rect(0, 0, 240, 1, UI_COLORS[UC_LINE]);
    cv_text(4, 4, &FONT_T, title, focus ? UI_COLORS[UC_WHITE] : c);
    cv_text(4 + text_w(&FONT_T, title) + 8, 4, &FONT_T, state, c);
    if (focus) cv_text(236 - text_w(&FONT_T, "KNOBS"), 4, &FONT_T, "KNOBS", UI_COLORS[UC_HI]);
    for (i = 0; i < 4; i++) {
        int32_t cx = 30 + 60 * i;
        const char *l = lab(i);
        if (!l) continue;
        du_text_c(cx, 20, &FONT_T, l, UI_COLORS[UC_DIM]);
        txt(i, t);
        du_text_c(cx, 34, &FONT_T, t, lit ? UI_COLORS[UC_WHITE] : UI_COLORS[UC_GRAY]);
    }
    ui_send((uint32_t)y0);
}

static const char *du_dl_lab(int k) { static const char *const L[4] = {"TIME", "FEEDBK", "TONE", "SEND"}; return L[k]; }
static const char *du_rv_lab(int k) { static const char *const L[4] = {"DECAY", "DAMP", "SEND", "LEVEL"}; return L[k]; }
static const char *du_fx_lab(int k) { return dubfx_shape_name(du_last, k); }
static const char *du_si_lab(int k) { return dubfx_siren_label(du_page, k); }
static void du_dl_txt(int k, char *t) { du_itoa(t, dubfx_delay_val(k)); }
static void du_rv_txt(int k, char *t) { du_itoa(t, dubfx_reverb_val(k)); }
static void du_fx_txt(int k, char *t) { dubfx_shape_text(du_last, k, t, 16); }
static void du_si_txt(int k, char *t) { dubfx_siren_text(du_page, k, t, 16); }

static void du_header(const ui_nav_t *n, const char *title, const char *right, int right_lit)
{
    cv_begin(240, 36, UI_COLORS[UC_BLACK]);
    cv_text(4, 8, &FONT_B, title, UI_COLORS[UC_WHITE]);
    cv_text(236 - text_w(&FONT_T, right), 4, &FONT_T, right, right_lit ? UI_COLORS[UC_HI] : UI_COLORS[UC_DIM]);
    if (n->msg_until && n->now < n->msg_until) {
        cv_text(text_w(&FONT_B, title) + 14, 4, &FONT_T, n->msg[0], UI_COLORS[UC_HI]);
        cv_text(text_w(&FONT_B, title) + 14, 18, &FONT_T, n->msg[1], UI_COLORS[UC_WHITE]);
    }
    ui_send(0);
}

static void du_draw_fx(const ui_nav_t *n)
{
    int i;
    char t[24];
    uint32_t held = (uint32_t)dubfx_held();
    du_target(t);
    du_header(n, "FX", t, du_roles_all() != 0);
    cv_begin(240, 100, UI_COLORS[UC_BLACK]);             /* the eighteen effects, five a row */
    for (i = 0; i < 18; i++) {
        int fx = DU_GRID[i], col = i % DU_COLS, row = i / DU_COLS, lit = held >> fx & 1u;
        int32_t x = 1 + col * 48, y = 1 + row * 24;
        cv_rect(x, y, 46, 22, lit ? UI_COLORS[UC_HI] : UI_COLORS[UC_LINE]);
        du_text_c(x + 23, y + 5, &FONT_T, DFX_NAME[fx], lit ? UI_COLORS[UC_BLACK] : UI_COLORS[UC_WHITE]);
    }
    ui_send(36);
    if (du_last >= 0) {                  /* an effect held: its four values take the two bands */
        du_draw_four(136, 104, DFX_NAME[du_last], "K1-K4", 1, 0, du_fx_lab, du_fx_txt);
    } else {
        du_draw_four(136, 52, "DUB DELAY", dubfx_delay_is_on() ? "ON" : "OFF", dubfx_delay_is_on(), du_focus == DU_FOCUS_DELAY,
                     du_dl_lab, du_dl_txt);
        du_draw_four(188, 52, "DUB REVERB", dubfx_reverb_is_on() ? "ON" : "OFF", dubfx_reverb_is_on(),
                     du_focus == DU_FOCUS_REVERB, du_rv_lab, du_rv_txt);
    }
}

/* a waveform glyph: w columns, the wave one and a half times across */
static void du_glyph(int wave, int32_t x0, int32_t y0, int32_t w, int32_t h, uint16_t c)
{
    int32_t x, py = y0 + h / 2;
    uint32_t r = 2463534242u;
    for (x = 0; x < w; x++) {
        float ph = (float)x / (float)w * 1.5f, v;
        ph -= (float)(int)ph;
        switch (wave) {
        case SIW_SQUARE: v = ph < 0.5f ? 0.8f : -0.8f; break;
        case SIW_TRIANGLE: v = 4.0f * (ph < 0.5f ? ph : 1.0f - ph) - 1.0f; break;
        case SIW_SAW: v = 2.0f * ph - 1.0f; break;
        case SIW_ISAW: v = 1.0f - 2.0f * ph; break;
        case SIW_NOISE: r ^= r << 13; r ^= r >> 17; r ^= r << 5; v = (float)(int32_t)r * (1.0f / 2147483648.0f); break;
        default: v = fm_sinf(FM_TWO_PI * ph); break;
        }
        {
            int32_t y = y0 + h / 2 - (int32_t)(v * (float)(h / 2 - 1));
            if (x > 0 && (y > py + 2 || y < py - 2) && wave != SIW_NOISE)   /* (an edge: joined up) */
                cv_rect(x0 + x, y < py ? y : py, 1, (y < py ? py - y : y - py) + 2, c);
            else
                cv_rect(x0 + x, y, 1, 2, c);
            py = y;
        }
    }
}

static void du_draw_lfo(const ui_nav_t *n)
{
    static const uint8_t ORDER[6] = {SIW_SINE, SIW_SQUARE, SIW_TRIANGLE, SIW_SAW, SIW_ISAW, SIW_NOISE};
    int i;
    int cur = dubfx_siren_wave(), act = dubfx_siren_active();
    du_header(n, "SIREN", SIW_NAME[cur], act);
    cv_begin(240, 64, UI_COLORS[UC_BLACK]);              /* the six waveforms, three a row (the keys are laid the same) */
    for (i = 0; i < 6; i++) {
        int w = ORDER[i], col = i % 3, row = i / 3, lit = act && w == cur, sel = w == cur;
        int32_t x = 2 + col * 79, y = 2 + row * 31;
        cv_rect(x, y, 77, 29, lit ? UI_COLORS[UC_HI] : sel ? UI_COLORS[UC_DIM] : UI_COLORS[UC_LINE]);
        du_glyph(w, x + 4, y + 2, 28, 25, lit ? UI_COLORS[UC_BLACK] : UI_COLORS[UC_WHITE]);
        cv_text(x + 36, y + 9, &FONT_T, SIW_NAME[w], lit ? UI_COLORS[UC_BLACK] : UI_COLORS[UC_WHITE]);
    }
    ui_send(36);
    cv_begin(240, 26, UI_COLORS[UC_BLACK]);              /* the four pages (SELECT turns them) */
    for (i = 0; i < SIP_N; i++) {
        int32_t x = 2 + i * 47;
        cv_rect(x, 2, 45, 20, i == du_page ? UI_COLORS[UC_HI] : UI_COLORS[UC_LINE]);
        du_text_c(x + 22, 6, &FONT_T, SIP_NAME[i], i == du_page ? UI_COLORS[UC_BLACK] : UI_COLORS[UC_WHITE]);
    }
    ui_send(100);
    du_draw_four(126, 114, SIP_NAME[du_page], "K1-K4", 1, 0, du_si_lab, du_si_txt);
}

static void du_draw_rec(const ui_nav_t *n)
{
    int row, col;
    char t[24];
    t[0] = 0;
    du_cat(t, DU_PEDAL_NAME[du_pedal], 24);
    du_header(n, "REC", t, 1);
    for (row = 0; row < 2; row++) {                       /* ten pedals, five a row: LED, name, footswitch */
        cv_begin(240, row == 0 ? 103 : 101, UI_COLORS[UC_BLACK]);
        for (col = 0; col < 5; col++) {
            int p = row * 5 + col, on = du_pedal_on(p), sel = p == du_pedal, dub = p >= 8;
            int32_t x = 1 + col * 48, y = 2;
            cv_rect(x, y, 46, 96, sel ? UI_COLORS[UC_WHITE] : UI_COLORS[UC_DIM]);
            cv_rect(x + 2, y + 2, 42, 92, dub ? UI_COLORS[UC_LINE] : UI_COLORS[UC_GRAY]);
            cv_rect(x + 2, y + 2, 42, 92, on ? (dub ? UI_COLORS[UC_LINE] : UI_COLORS[UC_LINE]) : UI_COLORS[UC_BLACK]);
            cv_rect(x + 17, y + 8, 12, 5, on ? UI_COLORS[UC_HI] : UI_COLORS[UC_DIM]);        /* the LED */
            cv_rect(x + 8, y + 22, 30, 3, on ? UI_COLORS[UC_HI] : UI_COLORS[UC_DIM]);        /* a knob's scale */
            cv_rect(x + 20, y + 28, 6, 10, UI_COLORS[UC_WHITE]);                               /* a knob's pointer */
            cv_rect(x + 8, y + 42, 30, 3, on ? UI_COLORS[UC_HI] : UI_COLORS[UC_DIM]);
            du_text_c(x + 23, y + 52, &FONT_T, DU_PEDAL_NAME[p], UI_COLORS[UC_WHITE]);
            cv_rect(x + 14, y + 70, 18, 18, on ? UI_COLORS[UC_HI] : UI_COLORS[UC_DIM]);     /* the footswitch */
        }
        ui_send(row == 0 ? 36 : 139);
    }
}


/* the sends: five parts side by side, two bars each (the chain's, the DUB's); 50 is the start (the bass's chain bar starts empty) */
static void du_draw_snd(const ui_nav_t *n)
{
    static const char *const PN[DS_NS] = {"DRUMS", "BASS", "KEYS", "LEAD", "PAD", "RISER"};
    int p, w;
    char t[12];
    uint16_t bc[3];
    bc[0] = UI_COLORS[UC_AMB];
    bc[1] = UI_COLORS[UC_HI];
    bc[2] = UI_COLORS[UC_WHITE];
    du_header(n, "SENDS", PN[du_snd_part], 1);
    cv_begin(240, 128, UI_COLORS[UC_BLACK]);
    for (p = 0; p < DS_NS; p++) {                              /* six columns of three bars: the chain, the DUB delay, the DUB reverb */
        int32_t x = 1 + p * 40;
        int sel = p == du_snd_part;
        cv_rect(x, 0, 38, 126, sel ? UI_COLORS[UC_WHITE] : UI_COLORS[UC_LINE]);
        cv_rect(x + 1, 1, 36, 124, UI_COLORS[UC_BLACK]);
        du_text_c(x + 19, 4, &FONT_T, PN[p], sel ? UI_COLORS[UC_WHITE] : UI_COLORS[UC_DIM]);
        for (w = 0; w < 3; w++) {
            int v = dubfx_send_val(p, w);                       /* 0..100 px */
            int32_t bx = x + 4 + w * 11;
            cv_rect(bx, 18, 9, 100, UI_COLORS[UC_LINE]);
            if (v) cv_rect(bx, 18 + 100 - v, 9, v, bc[w]);
        }
    }
    ui_send(36);
    cv_begin(240, 76, UI_COLORS[UC_BLACK]);
    t[0] = 0;
    cv_text(8, 6, &FONT_T, du_snd_part == DS_RISER ? "K1 LEVEL" : "K1 FX", bc[0]);
    du_itoa(t, dubfx_send_val(du_snd_part, 0) * 2);
    cv_text(90, 6, &FONT_T, t, UI_COLORS[UC_WHITE]);
    cv_text(8, 20, &FONT_T, "K2 DUB DELAY", bc[1]);
    t[0] = 0;
    du_itoa(t, dubfx_send_val(du_snd_part, 1) * 2);
    cv_text(90, 20, &FONT_T, t, UI_COLORS[UC_WHITE]);
    cv_text(8, 34, &FONT_T, "K3 DUB REVERB", bc[2]);
    t[0] = 0;
    du_itoa(t, dubfx_send_val(du_snd_part, 2) * 2);
    cv_text(90, 34, &FONT_T, t, UI_COLORS[UC_WHITE]);
    cv_text(8, 52, &FONT_T, du_snd_part == DS_RISER ? "SELECT: PART   100 % IS THE OLD RISER" : "SELECT: PART   100 % IS AS BEFORE", UI_COLORS[UC_GRAY]);
    cv_text(8, 64, &FONT_T, du_snd_part == DS_BASS ? "THE BASS HAD NO FX SEND: 0 IS NONE" : "ENV: BACK", UI_COLORS[UC_GRAY]);
    ui_send(164);
}

/* a redraw only when something changed (the panel's state or the message) or the screen was just entered */
static void dubui_draw(const ui_nav_t *n)
{
    uint32_t sig = du_signature(n);
    if (du_last_id == 0xFFFFFFFEu && sig == du_sig) return;
    du_last_id = 0xFFFFFFFEu;
    du_sig = sig;
    if (du_snd) du_draw_snd(n);
    else if (du_lfo) du_draw_lfo(n);
    else if (du_rec) du_draw_rec(n);
    else du_draw_fx(n);
}

/* ------------------------------------------------------------------------------------------ the sound system --- */
/* The simple home's corners: two subwoofers right, two mid cones left, seen from above, moving with the mix (dubfx.c's
   meters: the kick and the bass for the subs, the mids and highs for the mids). Each cone is a small canvas drawn and
   sent alone when its level (nine steps) changes, as the record's label is; a full draw of the screen (which wipes them)
   asks for them all again. */
static uint32_t du_cone_t;
static int8_t du_cone_q[4] = {-1, -1, -1, -1};
static uint8_t du_cone_force = 1;

static void dubui_cones_invalidate(void) { du_cone_force = 1; }

static void du_disc(int32_t cx, int32_t cy, int32_t r, uint16_t c)
{
    int32_t y;
    for (y = -r; y <= r; y++) {
        int32_t dx = (int32_t)fm_sqrtf((float)(r * r - y * y) + 0.5f);
        cv_rect(cx - dx, cy + y, 2 * dx + 1, 1, c);
    }
}

/* one cone: the frame, the surround, the cone, the dust cap; amp 0..8 swells the cone and the cap and lights them */
static void du_cone(int32_t cx, int32_t cy, int32_t R, int amp)
{
    int32_t x0 = cx - R - 1, y0 = cy - R - 1;
    cv_begin((uint32_t)(2 * R + 3), (uint32_t)(2 * R + 3), UI_COLORS[UC_BLACK]);
    du_disc(R + 1, R + 1, R, UI_COLORS[UC_LINE]);                                  /* the frame */
    du_disc(R + 1, R + 1, R - 2, UI_COLORS[UC_BLACK]);
    du_disc(R + 1, R + 1, R - 4, UI_COLORS[UC_DIM]);                               /* the surround */
    du_disc(R + 1, R + 1, R - 11 + (amp * 6) / 8 + 1, amp >= 6 ? UI_COLORS[UC_HI] : amp >= 4 ? UI_COLORS[UC_AMB] : amp >= 2 ? UI_COLORS[UC_DIM] : UI_COLORS[UC_LINE]);
    du_disc(R + 1, R + 1, R / 4 + amp / 2, amp >= 5 ? UI_COLORS[UC_WHITE] : UI_COLORS[UC_GRAY]);   /* the dust cap */
    cv_blit((uint32_t)(x0 < 0 ? 0 : x0), (uint32_t)(y0 < 0 ? 0 : y0));
    {
        int32_t y;
        for (y = y0 < 0 ? 0 : y0; y <= y0 + 2 * R + 2 && y < 240; y++) ui_sum_ok[y] = 0;   /* (the next full draw sends them again) */
    }
}

/* UniPorno's cassette, a Y2K doodle: the body, a label strip with scribbles, a window with two reels (their spokes turn
   with the record's counter, 1/256 turns: spin), the tape's low edge with its holes. w wide, 5/8 as tall, at x0, y0. */
static void du_dirty(int32_t y0, int32_t h)   /* (the next full draw sends these rows again, as after a cone) */
{
    int32_t y;
    for (y = y0 < 0 ? 0 : y0; y < y0 + h && y < 240; y++) ui_sum_ok[y] = 0;
}

static void du_star(int32_t cx, int32_t cy, int32_t r, uint16_t c)
{
    int32_t x0 = cx - r, y0 = cy - r, i;
    cv_begin((uint32_t)(2 * r + 1), (uint32_t)(2 * r + 1), UI_COLORS[UC_BLACK]);
    cv_rect(0, r, 2 * r + 1, 1, c);              /* a four-point sparkle: the long cross, a short diagonal pair */
    cv_rect(r, 0, 1, 2 * r + 1, c);
    for (i = 1; i <= r / 2; i++) {
        cv_rect(r - i, r - i, 1, 1, c);
        cv_rect(r + i, r - i, 1, 1, c);
        cv_rect(r - i, r + i, 1, 1, c);
        cv_rect(r + i, r + i, 1, 1, c);
    }
    cv_blit((uint32_t)(x0 < 0 ? 0 : x0), (uint32_t)(y0 < 0 ? 0 : y0));
    du_dirty(y0, 2 * r + 1);
}

static void du_reel(int32_t cx, int32_t cy, int32_t r, int spin, int fat)
{
    int32_t hr = r * 5 / 12 > 2 ? r * 5 / 12 : 2, i, d;
    du_disc(cx, cy, r, UI_COLORS[UC_AMB]);                /* the tape wound on it */
    du_disc(cx, cy, r - 1 > hr ? r - 1 : hr, UI_COLORS[UC_DIM]);
    du_disc(cx, cy, hr + 1, UI_COLORS[UC_WHITE]);         /* the hub */
    du_disc(cx, cy, hr - 1 > 0 ? hr - 1 : 1, UI_COLORS[UC_BLACK]);
    for (i = 0; i < 3; i++) {                              /* its three teeth */
        int a = spin + i * 85;
        for (d = 1; d <= hr; d++)
            cv_rect(cx + (d * UI_COS256(a)) / 256 - (fat ? 1 : 0), cy + (d * ui_sin256(a)) / 256 - (fat ? 1 : 0),
                    (uint32_t)(fat ? 2 : 1), (uint32_t)(fat ? 2 : 1), UI_COLORS[UC_WHITE]);
    }
}

static void du_cassette(int32_t x0, int32_t y0, int32_t W, int spin)
{
    int32_t H = W * 5 / 8, t = W >= 100 ? 2 : 1, rr = W * 11 / 100, rcy = H * 52 / 100;
    int32_t lx = W * 32 / 100, rx = W * 68 / 100, wx0 = W * 15 / 100, wx1 = W * 85 / 100, wy0 = H * 33 / 100, wy1 = H * 74 / 100;
    int fat = W >= 100;
    cv_begin((uint32_t)W, (uint32_t)H, UI_COLORS[UC_BLACK]);
    cv_rect(0, 0, W, H, UI_COLORS[UC_GRAY]);                                                   /* the body */
    cv_rect(t, t, W - 2 * t, H - 2 * t, UI_COLORS[UC_LINE]);
    cv_rect(W * 6 / 100, H * 7 / 100, W * 88 / 100, H * 22 / 100, UI_COLORS[UC_WHITE]);        /* the label */
    cv_rect(W * 6 / 100, H * 7 / 100, W * 8 / 100, H * 22 / 100, UI_COLORS[UC_AMB]);
    cv_rect(W * 19 / 100, H * 12 / 100, W * 44 / 100, t, UI_COLORS[UC_GRAY]);                  /* scribbles */
    cv_rect(W * 19 / 100, H * 20 / 100, W * 28 / 100, t, UI_COLORS[UC_GRAY]);
    cv_rect(W * 70 / 100, H * 14 / 100, W * 18 / 100, H * 9 / 100, UI_COLORS[UC_DIM]);
    cv_rect(wx0, wy0, wx1 - wx0, wy1 - wy0, UI_COLORS[UC_DIM]);                                /* the window */
    cv_rect(wx0 + t, wy0 + t, wx1 - wx0 - 2 * t, wy1 - wy0 - 2 * t, UI_COLORS[UC_BLACK]);
    cv_rect(lx, wy1 - 2 * t - 1, rx - lx, t, UI_COLORS[UC_AMB]);                               /* the tape between the reels */
    du_reel(lx, rcy, rr, spin, fat);
    du_reel(rx, rcy, rr, spin * 3 / 2, fat);
    cv_rect(W * 22 / 100, H * 80 / 100, W * 56 / 100, H * 16 / 100, UI_COLORS[UC_GRAY]);       /* the low edge */
    cv_rect(W * 22 / 100 + t, H * 80 / 100 + t, W * 56 / 100 - 2 * t, H * 16 / 100 - t, UI_COLORS[UC_LINE]);
    du_disc(W * 31 / 100, H * 88 / 100, rr / 3 + 1, UI_COLORS[UC_BLACK]);
    du_disc(W * 69 / 100, H * 88 / 100, rr / 3 + 1, UI_COLORS[UC_BLACK]);
    cv_rect(W * 45 / 100, H * 84 / 100, W * 4 / 100 + 1, H * 8 / 100, UI_COLORS[UC_BLACK]);
    cv_rect(W * 52 / 100, H * 84 / 100, W * 4 / 100 + 1, H * 8 / 100, UI_COLORS[UC_BLACK]);
    cv_blit((uint32_t)x0, (uint32_t)y0);
    du_dirty(y0, H);
}

static void du_sparkles(int splash, int q)
{
    static const int16_t NX[4] = {16, 56, 12, 50}, NY[4] = {84, 90, 152, 158};          /* now playing: round the cassette */
    static const int16_t SX[5] = {22, 214, 36, 204, 120}, SY[5] = {104, 112, 170, 168, 94};   /* the splash's */
    static const uint8_t R[2][4] = {{3, 5, 4, 2}, {2, 3, 5, 4}};                         /* a twinkle's sizes */
    int i, n = splash ? 5 : 4;
    for (i = 0; i < n; i++) {
        int32_t r = R[(q + i) & 1][(q / 2 + i) & 3];
        du_star(splash ? SX[i] : NX[i], splash ? SY[i] : NY[i], r, (q + i) % 3 == 0 ? UI_COLORS[UC_WHITE] : UI_COLORS[UC_HI]);
    }
}

static void dubui_cones(uint32_t now)
{
    static const int16_t CX[2] = {211, 211}, CY[2] = {28, 211}, CR[2] = {27, 27};   /* the right's: highs above, bass below */
    int i, a[2], qs, qm, splash = ui_shown_id() == US_SPLASH, sp = ui_hnav.spin, qc = (sp >> 2) & 0x3F, qk = (int)(now / 700u) & 7;
    if (!du_cone_force && now - du_cone_t < 40u) return;
    du_cone_t = now;
    qs = (int)(fm_sqrtf(dubfx_meter_sub()) * 8.0f + 0.5f);       /* (a square root: the quiet moves too) */
    qm = (int)(fm_sqrtf(dubfx_meter_mid()) * 8.0f + 0.5f);
    a[0] = qm;
    a[1] = qs;
    for (i = 0; i < 2; i++)
        if (du_cone_force || a[i] != du_cone_q[i]) {
            du_cone(CX[i], CY[i], CR[i], a[i]);
            du_cone_q[i] = (int8_t)a[i];
        }
    if (du_cone_force || qc != du_cone_q[2]) {
        if (splash) du_cassette(62, 100, 116, qc * 4 * 3);
        else        du_cassette(3, 99, 64, qc * 4 * 3);
        du_cone_q[2] = (int8_t)qc;
    }
    if (du_cone_force || qk != du_cone_q[3]) {
        du_sparkles(splash, qk);
        du_cone_q[3] = (int8_t)qk;
    }
    du_cone_force = 0;
}

/* UniPorno's transitions: the songs run in sections, and a section's end gets a white-noise riser on its own (the DUB
   siren's, the same as the keys C D E F of the top: 2 bars before a section of eight bars or more ends, 1 bar before a shorter one's),
   so the drop lands on the beat after it. Called with each snapshot; the last section has none. */
static void dubui_auto(const snap_t *s)
{
    static int32_t last_bar = -1, last_songs = -1;
    int i;
    if (!s->playing || du_fx || du_lfo || du_rec) { last_bar = -1; return; }
    if (s->songs != last_songs) {
        last_songs = s->songs;
        last_bar = s->bar;
        return;
    }
    if (s->bar == last_bar) return;
    last_bar = s->bar;
    for (i = 0; i + 1 < (int)s->n_secs; i++) {
        int len = s->secs[i].bars, end = s->secs[i].start + len;
        if (len < 4) continue;
        if (len >= 8 && s->bar == end - 2) { dubfx_riser(2); return; }
        if (len < 8 && s->bar == end - 1) { dubfx_riser(1); return; }
    }
}

/* the knobs' overlay (the home screen's bottom left, the Parts screen's whole foot): drawn each frame it shows, and the rows it
   covered sent again once it is over, so the screen's own text comes back */
#define DU_OV_Y 190
#define DU_OV_H 50
static void du_ov_dirty_rows(void) { du_dirty(DU_OV_Y, DU_OV_H); }

static void dubui_overlay(uint32_t now, int w)
{
    int i, cw = w / 4;
    if (!du_ov_t) return;
    if (now - du_ov_t > 2500u) {
        if (du_ov_on) { du_ov_dirty_rows(); du_ov_on = 0; }
        return;
    }
    du_ov_on = 1;
    cv_begin((uint32_t)w, DU_OV_H, UI_COLORS[UC_BLACK]);
    cv_rect(0, 0, w, 1, UI_COLORS[UC_LINE]);
    cv_text(4, 4, &FONT_T, du_ov_head, UI_COLORS[UC_HI]);
    for (i = 0; i < 4; i++) {
        int32_t x = 4 + i * cw, bw = cw - 8, fill = (int32_t)du_ov_val[i] * bw / 100;
        uint16_t c = i == du_ov_k ? UI_COLORS[UC_WHITE] : UI_COLORS[UC_GRAY];
        char v[6];
        v[0] = 0;
        du_itoa(v, du_ov_val[i]);
        cv_text(x, 20, &FONT_T, du_ov_lab[i], i == du_ov_k ? UI_COLORS[UC_HI] : UI_COLORS[UC_DIM]);
        cv_text(x, 29, &FONT_XS, v, c);
        cv_rect(x, 46, bw, 2, UI_COLORS[UC_LINE]);
        cv_rect(x, 46, fill, 2, i == du_ov_k ? UI_COLORS[UC_AMB] : UI_COLORS[UC_GRAY]);
    }
    cv_blit(0, DU_OV_Y);
    du_dirty(DU_OV_Y, DU_OV_H);
}
