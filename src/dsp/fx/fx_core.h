/* fx_core.h -- Universal Soundpipe FX wrapper for XDJ-AZ (EP147).
 *
 * Implements the 9 Pioneer/XDJ-AZ effect cores used by the software mixer:
 *   FX_ECHO, FX_DELAY, FX_REVERB, FX_FLANGER, FX_PHASER, FX_FILTER,
 *   FX_BITCRUSH, FX_NOISE, FX_GCOMP
 *
 * Zero-allocation audio-thread design:
 *   - All small per-effect state (filter/allpass/hold/LFO cursors) is
 *     EMBEDDED in the FxCore struct, so a type switch is a plain reset,
 *     never a malloc.
 *   - The only large resource, the stereo delay-line pool, is
 *     caller-supplied: allocated ONCE outside the audio thread at init.
 *     The audio path only indexes into it. A too-small (or missing) pool
 *     clamps the delay length (exact-bypass when 0) -- it never crashes.
 *   - fx_core_retype() is safe to call from the audio thread: no locks,
 *     no allocation, no logging.
 *
 * B1/B6: 2nd-order LFO (triangle) per FxCore with safe clamp.
 * B3: engage/off fade envelope (first-order).
 */
#ifndef FX_CORE_H
#define FX_CORE_H

#include "lab_common.h"
#include <stdint.h>

/* --- B1/B6 constants --------------------------------------------------- */
/* 2nd LFO period ranges (ms) per class, from RX3:
 *  FILTER: 10–100, FLANGER: 11–100, PHASER: 6–33.
 *  These are converted to Hz at runtime: f = 1000/period_ms.
 *  LFO_GAIN_SMOOTHING_TIME: 3.333 s (first-order smoothing on LFO gain).
 *  SAFE_LFO_LIMIT: 0.0090861f (1/110) -- amplitude clamp for 2nd LFO. */
#define LFO_GAIN_SMOOTHING_TIME   3.333f
#define SAFE_LFO_LIMIT            0.0090861f

/* 2nd LFO period bounds (ms) per FX class */
#define FILTER_2NDLFO_MIN_MS      10.0f
#define FILTER_2NDLFO_MAX_MS      100.0f
#define FLANGER_2NDLFO_MIN_MS     11.0f
#define FLANGER_2NDLFO_MAX_MS     100.0f
#define PHASER_2NDLFO_MIN_MS      6.0f
#define PHASER_2NDLFO_MAX_MS      33.0f

/* B3: BFX smoothing engage/off -- block-based constants.
 * BEAT_EFFECT_SMOOTHING_TIME=4.351 @0x41db0c (engage)
 * BEAT_EFFECT_SMOOTHING_TIME_LONG=1499.14 @0x41db08 (off/fade-out)
 * Unit assumption: DSP blocks of 64 frames @ 44.1 kHz = 1.451 ms/block.
 * BFX_SMOOTH_BLOCKS = round(engage_ms / 1.451), BFX_SMOOTH_LONG_BLOCKS = round(long_ms / 1.451).
 * Seed values marked #define for runtime tuning without re-engine. */
#define BFX_SMOOTH_BLOCKS         3       /* ~4.35 ms engage fade-in */
#define BFX_SMOOTH_LONG_BLOCKS    1033    /* ~1499 ms off fade-out */

typedef enum {
    FX_ECHO = 0,
    FX_DELAY,
    FX_REVERB,
    FX_FLANGER,
    FX_PHASER,
    FX_FILTER,
    FX_BITCRUSH,
    FX_NOISE,
    FX_GCOMP,
    FX_TYPE_COUNT
} FxType;

typedef struct FxCore {
    FxType type;
    float fs;
    float color;   /* 0..1, 0.5 neutral */
    float param;   /* 0..1 */
    float bpm;     /* source BPM for synced effects */
    /* embedded small state (reset on retype) */
    int      write_pos;
    float    lfo_phase;          /* primary LFO (flanger/phaser sweep) */
    /* B1: 2nd-order triangle LFO for gain/param modulation */
    float    lfo2_phase;         /* phase accumulator for 2nd LFO */
    float    lfo2_freq;          /* Hz (derived from param) */
    float    lfo2_gain;          /* smoothed modulation depth (0..SAFE_LFO_LIMIT) */
    float    lfo2_gain_target;   /* target depth per param */
    /* filter biquad state */
    float    f_x1_l, f_x2_l, f_y1_l, f_y2_l;
    float    f_x1_r, f_x2_r, f_y1_r, f_y2_r;
    /* phaser allpass state */
    float    ap_x1_l[4], ap_y1_l[4];
    float    ap_x1_r[4], ap_y1_r[4];
    /* bitcrush hold state */
    float    hold_l, hold_r;
    int      hold_cnt;
    uint32_t rand_seed;
    /* B3: engage/off fade envelope (first-order, block-aligned) */
    float    env_gain;           /* current envelope gain 0..1 */
    float    env_target;         /* target gain (0 or 1) */
    float    env_coef;           /* smoothing coefficient per block */
    /* caller-supplied delay pool: L = pool[0 .. cap/2), R = pool[cap/2 .. cap).
     * cap is the TOTAL float count; the per-channel delay length is cap/2.
     * cap == 0 (or pool == NULL) => delay-based cores exact-bypass. */
    float  *pool;
    int     cap;
    int     active;
} FxCore;

/* Control/setup thread only: bind type, fs and the caller's delay pool.
 * Returns 1 on success, -1 if fx/fs are invalid. No allocation. */
int  fx_core_init(FxCore *fx, FxType type, float fs, float *pool, int cap);

/* Control OR audio thread: switch the active effect core. Pure state reset,
 * zero heap. Safe under the no-allocation audio-thread rule. */
void fx_core_retype(FxCore *fx, FxType type);

void fx_core_set_params(FxCore *fx, float color, float param, float bpm);
void fx_core_process(FxCore *fx, const Stereo *in, Stereo *out, int n);

#endif /* FX_CORE_H */
