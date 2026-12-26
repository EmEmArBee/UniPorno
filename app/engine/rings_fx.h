/* SPDX-License-Identifier: MIT */
/* Adapted from Mutable Instruments Rings, MIT, Emilie Gillet (see rings_fx.c). */
/* Rings' reverb and chorus, one step a call: the lo-fi chain's reverb and chorus (fx.c; Sam's pick, Task 7c). Float
   in and out, 16-bit delay memory. */
#ifndef ENGINE_RINGS_FX_H
#define ENGINE_RINGS_FX_H
#include <stdint.h>


/* The reverb's memory and state cleared, its LFOs restarted. */
void rfx_reverb_clear(void);
/* The chorus's memory cleared, its LFOs restarted. */
void rfx_chorus_clear(void);
/* Both LFOs of each restarted, their memory kept (a ringing tail rings on). */
void rfx_lfo_restart(void);
/* DUB/VNL: the reverb's time (default 0.485), damping (0.788), return level (a factor of the default) and input gain
   (a factor: 0 feeds it nothing, a freeze). Any time; the defaults give the original reverb exactly. */
void rfx_reverb_set(float krt, float klp, float out_mul, float in_mul);
/* One step of the reverb at the plate's rate (11.025 kHz) on the mono send x: its two loops' outputs, left and
   right. */
void rfx_reverb(float x, float *l, float *r);
/* One step of the chorus at our chorus's rate (7.35 kHz) on the mono chords' bus x, at position p (0-1, the chords
   patch's chorus: Rings' amount p and depth 0.15 + 0.5 p): the wet sides, left and right, already scaled by the
   amount; the dry is scaled by rfx_chorus_dry(p). */
void rfx_chorus(float x, float p, float *l, float *r);
float rfx_chorus_dry(float p);
/* Tests: stored float states that are neither 0 nor at least 1e-20 in magnitude. */
int rfx_tiny(void);

#endif
