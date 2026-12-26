# DUB/VNL

DUB/VNL is a fork of [VNL-1](https://github.com/pianomansam/fm1-vnl) (a generative lo-fi groovebox for the M-VAVE FM-1, by
pianomansam) with a drop-in FX section after [GIO-1](https://github.com/GuinanNo1/fm1-gio) (Charles Vestal and Ian Guinan),
a DUB delay and a DUB reverb. Firmware identity `FM-1_95`. With nothing held and both DUBs off it plays exactly as VNL-1 does
(the same audio, bit for bit).

## Controls

| Control | Does |
| --- | --- |
| ENV | the Mixer (it was FX's in VNL-1) |
| FX | the FX mode on / off. Its screen shows the effects held, where they go (MASTER or a part) and both DUBs |
| keys in the FX mode | the effects play while the key is held, each easing in (30 ms) and out (250 ms) |
| G# (any screen) | the DUB delay on / off. Held 0.5 s: the knobs go to it |
| A# (any screen) | the DUB reverb on / off. Held 0.5 s: the knobs go to it |
| D (any screen but Sections) | the noise (the bed: surface noise and ambience) muted / back |
| mixer | the lowest step (-12) is silence now (it was -12 dB); the lead's ear candy follows the lead's level |
| K1-K4, a DUB on | the DUB's four values; with both on, the knobs follow the last one turned on or held |
| K1-K4, FX mode, an effect held | that effect's four values (below) |

The mixer keys F G A B C (drums, bass, accompaniment, lead, pad) keep muting (tap) and soloing (hold) on every screen.
F# (the end-of-section move) is as in VNL-1 and works in the FX mode too.

### The effects (FX mode)

Keys from E (MI): the white keys E F G A B C D E F, then the black keys C# D# F# G# A# C# D# F#, and the top white key.
Hold an effect and turn K1-K4: they shape that effect (the screen shows the four names and values).

| Key | Effect | K1 | K2 | K3 | K4 |
| --- | --- | --- | --- | --- | --- |
| E | THROW (the mix thrown into the delay) | send | feedback | tone | reverb |
| F | TIME (the delay's time scaled, the repeats bend) | ratio | send | feedback | glide |
| G | SWELL (reverb swells in) | level | rise | decay | damping |
| A | REVERB | level | decay | damping | return |
| B | WASH (reverb drowns the mix) | level | decay | dark | duck |
| C | FREEZE (the mix is fed in, then the tank rings on) | fill | decay | dark | level |
| D | LOWPASS (closing; 2-pole) | cutoff | resonance | speed | mix |
| E | HIGHPASS (opening; 2-pole) | cutoff | resonance | speed | mix |
| F | SWEEP (resonant low-pass, two bars a turn) | range | resonance | rate | mix |
| C# | PHASER (six stages, stereo) | rate | depth | feedback | mix |
| D# | GATE (rhythmic chop) | rate 1/8-1/32 | duty | depth | smooth |
| F# | DROP | mode: drums+bass, drums, bass, no drums | | | |
| G# (2nd) | STUTTER (a slice caught at a 16th and repeated, fixed) | length 1/8-1/32 | tone | | |
| A# (2nd) | ROLL (the slice halves down to a 64th while the master swells) | start length | ramp | crescendo | tone |
| C# (2nd) | TAPESTOP (slows to a stop while held, spins up on release) | stop time | start time | curve | |
| D# (2nd) | CRUSH (bit and sample-rate reduction) | bits | rate | mix | drive |
| F# (top) | REVERSE (a slice caught and played backwards) | length 1/32, 1/16, 1/8, MAX (the whole buffer, about 0.4 s) | tone | | |
| top white key | SIREN (the DUB siren, its last waveform) | pitch | fall | LFO rate | level |

LOWPASS, HIGHPASS and SWEEP can be aimed at one part: hold the effect key, then hold a mixer key with it (F drums, G bass,
A accompaniment, B lead, C pad); let go of the mixer key and it goes back to the master. The other effects always act on the
master. VNL-1's own held stutter (the top white key, G5) is out of the way outside the FX mode: STUTTER replaces it. Stutter,
Roll, Reverse and Tape stop share the stutter's buffer, so they wait for each other.

### The DUB siren (LFO)

LFO opens the siren: six black keys play its waveforms while held (F#, G#, A# of the middle group, C#, D#, F# of the top): sine,
square, triangle, saw, inverted saw, white noise (a noise low-passed by the siren's pitch). The pitch rises while the key is held
and falls when it is let go. SELECT turns four pages, K1-K4 their values:

| Page | K1 | K2 | K3 | K4 |
| --- | --- | --- | --- | --- |
| OSC | pitch (50) | rise (0) | fall (0) | level (4) |
| LFO | rate | depth | shape: the key's own waveform by default (a sine wave with a sine LFO, a square with a square...), or one chosen, one a click | tremolo |
| ENV / FILTER | attack | release | cutoff | resonance |
| SEND | delay | reverb | drive | start: from zero, as it fell (the default), resume |
| RISER | level (6) | length (x0.5 to x2) | bright | random |

START (SEND page, K4): FROM ZERO every press starts from the base pitch; AS IT FELL continues from wherever the fall had got to; RESUME
keeps the pitch it reached when you let go and the LFO's phase, and goes on from there on the next press.

The top C, D, E and F keys in the LFO mode play white-noise risers, one a press, tied to the song's tempo: C 2 beats (a short
high-passed sweep), D 4 beats (a resonant band sweep with a random tremolo), E 8 beats (a band sweep gated by random steps that
quicken and fill), F 16 beats (a long crescendo whose cutoff flutters by random steps). Each press draws its own random start and
pattern (RANDOM scales it); LENGTH scales the beats, BRIGHT the top of the sweep.

The siren joins the music before the lo-fi chain's wet step, so the DUB delay and reverb (and its own sends) catch it. Its level starts at 4
(turn it up on the OSC page or in the FX page's SIREN). It plays with the song stopped too. In the FX
mode the top white key plays it with four essential values (pitch, fall, LFO rate, level).

### Stop, the DUB delay and reverb

With the DUB delay or reverb on (or the siren sounding) the lo-fi chain stays open when the song is stopped: the echoes and the
tail ring on (a delay with its feedback high sings until you switch it off). Switch them off and it fades and shuts as VNL-1's stop does.

### Sends per part (the mixer's third page)

ENV opens the mixer; SELECT to its second page (pad, texture) and once more opens the SENDS screen (SELECT back from the first part
returns). SELECT picks the part (drums, bass, keys, lead, pad): K1 is its send into VNL-1's own chain (chorus, delay, plate; 100 % is
what it always had; the bass had none, so its value is how much of the keys' it gets, 0 at the start), K2 its send into the DUB delay
and reverb (100 % is the DUB's send as set on the delay and reverb).

The DUB delay and reverb are VNL-1's own delay line and plate with their controls opened, not units of their own (the FM-1's memory
has no room for a second reverb), so the two sends meet at them. The rule: a DUB switched on takes its unit over. With the DUB delay on,
the delay is fed only by the DUB sends (K2) and K1 reaches the chorus and the plate; with the DUB reverb on, the plate is fed only by the
DUB sends and K1 reaches the chorus and the delay; with both on, K1 reaches the chorus alone. With both off, K1 reaches all three and K2
does nothing. With a send moved the mix keeps the parts' buses apart, as it does when a part is soloed or its level changed; at the
defaults the audio is bit for bit VNL-1's.

### The pedalboard (REC held)

REC held 0.6 s opens the chain's stages as pedals: NOISE, FILTERS, MUD, COMP, GLUE (first row); CHORUS, DELAY, REVERB, DUB DLY, DUB
REV (second row). The first ten white keys (F to A) switch the pedals on and bypass; SELECT moves the selection; K1-K4 edit the DUB
pedals. A tap of REC is VNL-1's own (the Saved list). Values (K1-K4, 100 % the chain's own): NOISE the mixer's texture level; CHORUS depth;
DELAY return, feedback, tone; REVERB return, decay, damping; DUB DLY and DUB REV their four values. FILTERS, MUD, COMP and GLUE have
none. The order of the stages is the engine's: each runs at its own rate and shares
the sends, so it cannot be changed from the panel.

### The home screen

The boot screen has the name, DUB/VNL, above a record in the middle, the cones in the corners. The simple home (now playing) has a smaller record and a small sound system in its corners: two subwoofer cones on the right moving
with the kick and the bass (under about 150 Hz), two mid cones on the left moving with the mids and highs (over about 400 Hz), seen
from above. The product name on the main screen reads DUB/VNL.

### The DUB delay and reverb

The delay is the lo-fi chain's tape delay (7.35 kHz, dark by design) with its controls open: K1 time (about 60 ms to 1 s),
K2 feedback (up to 110 %, past 85 % it saturates and sings without blowing up), K3 tone of the loop, K4 send (the whole mix
into the delay). The reverb is Rings' reverb with K1 decay, K2 damping, K3 send (the whole mix into it), K4 return level.

## What is not in it

GIO-1's Octave (a bass octave up) is not ported: it leans on GIO-1's own engine. Stutter, Roll and Tape stop are written
fresh on VNL-1's stutter buffer, not GIO-1's.

## Credits

VNL-1 by pianomansam, on fm1-base and felucca-bsp (see CREDITS.md). The FX section's names and keys-held behaviour
follow GIO-1 (MPL-2.0); its code and DSP are written here for VNL-1's master. Licence as VNL-1: GPL-3.0-or-later source,
GPL-3.0-only binary.
