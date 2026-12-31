/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DUB/VNL: the FX section (after GIO-1's drop-in effects), the DUB delay and the DUB reverb.

   The drop-in effects work while their key is held, each easing in and out. LowPass, HighPass and Sweep may be aimed
   at one part's bus (an effect key held, then a mixer key held with it); every other effect acts on the master.
   The DUB delay is the lo-fi chain's tape delay (fx.c) with its time, feedback, tone and send under the knobs; the
   DUB reverb is Rings' reverb (rings_fx.c) with its decay, damping, send and level under them. With nothing held and
   both DUBs off, every value is the one VNL-1 always had: the mix is unchanged. */
#ifndef ENGINE_DUBFX_H
#define ENGINE_DUBFX_H
#include <stdint.h>

/* the drop-in effects, in the order of their names */
enum { DFX_THROW, DFX_TIME, DFX_SWELL, DFX_REVERB, DFX_WASH, DFX_FREEZE, DFX_LOWPASS, DFX_HIGHPASS, DFX_SWEEP,
       DFX_PHASER, DFX_GATE, DFX_DROP, DFX_STUTTER, DFX_ROLL, DFX_TAPESTOP, DFX_CRUSH, DFX_REVERSE, DFX_SIREN, DFX_N };
extern const char *const DFX_NAME[DFX_N];

/* what the wet loop (fx.c) asks each block: 1 / 0 values when nothing is engaged */
typedef struct {
    float dl_time_s;      /* the delay's time in seconds, 0: the tempo's (a dotted 8th) */
    float dl_time_mul;    /* its factor (Time x2 halves it) */
    float dl_fb;          /* feedback; above 0.85 the loop saturates */
    float dl_lpk;         /* the loop's one-pole coefficient at the delay's rate */
    float dl_send;        /* the master mix into the delay (0: only the parts' own sends) */
    float dl_send_mul;    /* the parts' sends' factor */
    float dl_glide;       /* the time's glide factor (1: VNL-1's) */
    float dl_ret;         /* the delay's return level (the delay pedal; 1) */
    float ch_depth;       /* the chorus's depth factor (the chorus pedal; 1) */
    float dry_duck;       /* the dry mix's gain under the reverb (Wash ducks it; 1) */
    float rv_send;        /* the master mix into the reverb */
    float rv_send_mul;
    float rv_krt, rv_klp, rv_out, rv_in;   /* Rings' reverb: time, damping, return level, input gain factor */
} dubfx_wet_t;
void dubfx_wet(dubfx_wet_t *w);

/* the render's (voices.c, after the stutter): the master effects on a chunk; the 16th's tick (app.c): samples a
   16th, its place in the bar; the drop-in effects' amounts, for the lights */
void dubfx_block(float *l, float *r, uint32_t n);
void dubfx_step(float s16, int st);
unsigned dubfx_drop_mask(void);              /* the role bits (V_*) Drop mutes now, 0 when it is not held */

/* the sound system's two meters for the home screen (ui/dubui.c's cones): the low band (the kick and the bass, under about
   150 Hz) and the mids and highs (over about 400 Hz), 0..1, fast up and slower down; read from the main loop */
float dubfx_meter_sub(void);
float dubfx_meter_mid(void);

/* the DUB siren: an oscillator with a pitch that rises while the key is held and falls when it is let go, an LFO, a
   filter and sends into the delay and the reverb. Added to the music before the lo-fi chain's wet step (voices.c), so
   the DUB delay and reverb catch it. Four pages of four values; the FX page's SIREN shows four of them. */
enum { SIW_SINE, SIW_SQUARE, SIW_TRIANGLE, SIW_SAW, SIW_ISAW, SIW_NOISE, SIW_N };
enum { SIP_OSC, SIP_LFO, SIP_ENV, SIP_SEND, SIP_RISER, SIP_N };
extern const char *const SIW_NAME[SIW_N];
extern const char *const SIP_NAME[SIP_N];
void dubfx_siren(float *m, uint32_t n, float *sx, float *sy);   /* (UniPorno: sy the same for the reverb's sends) */   /* sx, if not NULL, gets the siren's own samples too (zeros when it is silent) */
void dubfx_siren_key(int wave, int on);       /* a waveform's key down / up (the siren's own gate) */
void dubfx_riser(int kind);                   /* a white-noise riser, kind 0..3 (the keys C D E F of the top): 2, 4, 8, 16 beats of the song's tempo */
int dubfx_riser_active(void);

int dubfx_siren_wave(void);
int dubfx_siren_active(void);                 /* sounding now (the key held, or still dying away) */
int dubfx_keep(void);                         /* the DUB delay or reverb on, or the siren sounding: the lo-fi chain stays open when stopped */
void dubfx_siren_knob(int page, int k, int detents);
int dubfx_siren_val(int page, int k);         /* 0..100 */
const char *dubfx_siren_label(int page, int k);
int dubfx_siren_text(int page, int k, char *out, int max);

/* the mixer's sends per part (ENV's second screen after the levels): each part's send into VNL-1's own chain (the chorus, the
   delay, the plate: a factor of what the part had, 1 at 50) and into the DUB delay and reverb (a factor of the DUB's send, 1 at 50).
   The bass had no send into the chain: its value is how much of the keys' it gets (0 at the start). At the defaults nothing changes. */
enum { DS_DRUMS, DS_BASS, DS_KEYS, DS_LEAD, DS_PAD, DS_N, DS_RISER = DS_N, DS_NS };   /* (UniPorno: DS_RISER, the sends page's last: its LEVEL, its DELAY and REVERB sends) */
float dubfx_send_fx(int part);
float dubfx_send_dub(int part);                /* the DUB DELAY's send */
float dubfx_send_rev(int part);                /* UniPorno: the DUB REVERB's own send */
void dubfx_sends_reset(void);                 /* UniPorno: the sends back to their start (a new song, when KEEP MIX is off) */
int dubfx_sends_custom(void);                 /* any send not at its start: the mix then keeps the parts' buses apart (voices.c) */
void dubfx_send_knob(int part, int which, int detents);   /* which 0 the chain (the riser: its level), 1 the DUB delay, 2 the DUB reverb */
int dubfx_send_val(int part, int which);      /* 0..100 */

/* the REC pedalboard's stages: a pedal's bypass (the chain's order is the engine's, not the panel's) */
enum { PD_NOISE, PD_FILTERS, PD_MUD, PD_COMP, PD_GLUE, PD_CHORUS, PD_DELAY, PD_REVERB, PD_N };
void dubfx_pedal_set(int pedal, int on);
const char *dubfx_pedal_label(int pedal, int k);        /* NULL: no such value */
int dubfx_pedal_val(int pedal, int k);                  /* 0..100, 50 the chain's own value */
void dubfx_pedal_knob(int pedal, int k, int detents);
int dubfx_pedal_is_on(int pedal);
unsigned dubfx_stage_off(void);              /* VX_OFF_* bits for the stages bypassed (app.c's C_AB adds them) */
int dubfx_plate_off(void);                   /* the reverb pedal's bypass, for fx_ab */

/* the panel's (ui/dubui.c, the main loop) */
void dubfx_init(void);
void dubfx_hold(int fx, int on);             /* an effect's key down / up */
void dubfx_aim(unsigned roles);              /* the mixer keys held with it: role bits (V_*), 0 the master */
void dubfx_shape(int fx, int k, int detents); /* K1-K4 while an effect is held: that effect's four values */
int dubfx_shape_val(int fx, int k);          /* 0..100 */
/* UniPorno's macros: K1 cutoff, K2 resonance, K3 complexity, K4 world openness (0-100). A turn moves one by 2 % a detent; with a
   part's role bits (its mixer key held) K1 and K2 are that part's own. Returns the value. */
int dubfx_macro_val(int k);
int dubfx_macro_turn(int k, int detents, unsigned roles);
const char *dubfx_shape_name(int fx, int k); /* NULL: the knob does nothing for this effect */
int dubfx_shape_text(int fx, int k, char *out, int max);   /* its value as shown (Drop's mode in words) */
void dubfx_delay(int on);
void dubfx_reverb(int on);
int dubfx_delay_is_on(void);
int dubfx_reverb_is_on(void);
int dubfx_held(void);                        /* bit per effect held now */
void dubfx_delay_knob(int k, int detents);   /* K1-K4: time, feedback, tone, send */
void dubfx_reverb_knob(int k, int detents);  /* K1-K4: decay, damping, send, level */
int dubfx_delay_val(int k);                  /* 0..100 */
int dubfx_reverb_val(int k);

#endif
