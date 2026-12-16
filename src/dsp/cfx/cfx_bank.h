/* cfx_bank.h -- XDJ-AZ Color FX bank layer on top of the RRMODS cfx_dsp cores.
 *
 * Replaces the RX3 LabCfxManager (7 effect types). Four FLX6 banks of four
 * button slots each; type encoding: type = bank*4 + slot (0..15), plus a
 * bonus index 16 for Noise+ (cfx_noise at PARAMETER full = noisier band).
 *
 * Bank 0: Off . Sweep . Space . Noise
 * Bank 1: Off . Crush . Jet . Gate/Comp
 * Bank 2: Off . Tremolo . Zip . Classic Sweep
 * Bank 3: Off . Vowel . Pitch+ . Filter Echo
 *
 * Control-thread entry point: cfx_bank_set. Audio-thread: cfx_bank_process.
 * No locks, no allocation, no logging on the audio path. Delay-line memory
 * (Space/Pitch/Jet/FilterEcho/Zip) comes from one caller pool supplied to
 * cfx_bank_init.
 */
#ifndef CFX_BANK_H
#define CFX_BANK_H
#include <stdint.h>
#include "lab_common.h"
#include "cfx_dsp.h"

/* One instance of each RRMODS core; only the selected kind is live. */
union CfxAny {
  cfx_crush crush;
  cfx_sweep sweep;
  cfx_space space;
  cfx_noise noise;
  cfx_pitch pitch;
  cfx_jet jet;
  cfx_gcomp gcomp;
  cfx_fecho fecho;
  cfx_trem trem;
  cfx_zip zip;
  cfx_csweep csweep;
  cfx_vowel vowel;
};

/* Complete type: LabDspGraph embeds `CfxBank bank[4]` by value, so the
 * struct (not an opaque tag) must be visible to dsp_graph.h. */
typedef struct CfxBank {
  float fs;
  union CfxAny fx;
  float *pool;
  int cap;
  int kind; /* EF_* last installed, -1 = none */
  int cur;  /* EF_* currently running (EF_OFF = passthrough) */
  unsigned type;
  float color, param;
} CfxBank;

/* Slice 'pool' (cap floats) into this channel's effect delay lines.
 * Returns 1 on success; a too-small pool leaves the affected effects
 * exact-bypass (they check capacity themselves). */
int cfx_bank_init(CfxBank *b, float fs, float *pool, int cap);

/* type: 0..15 = bank*4+slot, 16 = Filter Echo bonus. 0/4/8/12 slots are Off.
 * color/parameter in 0..1. Control thread only. Returns 1 accepted, -1 bad. */
int cfx_bank_set(CfxBank *b, unsigned type, float color, float parameter);

/* Audio thread: one block of interleaved stereo frames, in and out may be
 * the same buffer. n frames (64 in the AZ pipeline). */
void cfx_bank_process(CfxBank *b, const float *in, float *out, int n);

/* 1 if this bank's current effect runs post-fader (reverb/tail class). */
int cfx_bank_is_post(const CfxBank *b);
/* 1 if it must run before the channel EQ (hit-gate class listens to dry). */
int cfx_bank_is_pre(const CfxBank *b);

#endif
