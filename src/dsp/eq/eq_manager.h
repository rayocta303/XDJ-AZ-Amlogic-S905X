/* eq_manager.h -- Clean EQ/Isolator Manager for EP147.
 *
 * Implements two modes:
 * 1. Normal (±12/26 dB): 3-band biquad series (Low Shelf, Peak, High Shelf).
 * 2. Isolator (-∞ to +6 dB): Linkwitz-Riley 4th-order (LR4) crossover.
 *
 * Designed for zero-allocation audio thread processing.
 */
#ifndef EQ_MANAGER_H
#define EQ_MANAGER_H

#include "lab_common.h"
#include <stdint.h>

/* Filter coefficients struct (5 values per biquad) */
typedef struct {
    float b0, b1, b2, a1, a2;
} BiquadCoeff;

/* Single biquad stage state with stereo memory */
typedef struct {
    float x1_l, x2_l, y1_l, y2_l;
    float x1_r, x2_r, y1_r, y2_r;
    BiquadCoeff coeff;
} BiquadState;

/* EQ Band structure (shelf or peaking) */
typedef struct {
    BiquadState stage;
    float gain_db;
    float freq;
} EqBand;

typedef struct {
    float fs;
    int mode; // 0 = Normal EQ, 1 = Isolator

    // Normal EQ Stages (3 bands in series)
    EqBand low_shelf;
    EqBand mid_peak;
    EqBand high_shelf;

    // Isolator Stages (LR4: 4th-order LP/HP pairs)
    // Crossover 1 (Low/Mid split @ 300 Hz):
    BiquadState iso_low_lp1, iso_low_lp2;   // Low band output
    BiquadState iso_rest_hp1, iso_rest_hp2; // Rest (Mid + High)

    // Crossover 2 (Mid/High split @ 3000 Hz on Rest):
    BiquadState iso_mid_lp1, iso_mid_lp2;   // Mid band output
    BiquadState iso_high_hp1, iso_high_hp2; // High band output

    float gain_l, gain_m, gain_h;   /* normalized knob values [0..1] */
    float lin_l, lin_m, lin_h;      /* pre-computed linear isolator gains */

    /* D2 EQ parameter glide (RX3 SMOOTHING_ADDTIMING=14 @0x429aa0,
     * SMOOTHING_SLOPE=1.0 @0x429aa4; TwoBandEqualizer variant @0x42d058/5c
     * carries the same 14/1 pair).
     *
     * 18 values are glided: the 3 active Normal-EQ biquad coefficient sets
     * (5 floats each, indices 0..14) plus the 3 Isolator linear band gains
     * (indices 15..17). The control thread re-targets the glide in
     * eq_manager_set_gains(); the audio thread advances it once per
     * 64-frame graph block inside eq_manager_process() using a first-order
     * step (alpha = SLOPE / ADDTIMING, tau ~ 14 blocks = 896 samples =
     * 20.3 ms @44.1 kHz). Grain choice: AZ publishes EQ parameter changes
     * through dsp_seq-driven control updates consumed at 64-frame block
     * cadence, so the block grain is the closest match to RX3's 14-step
     * ADDTIMING semantics; until target telemetry confirms the native unit
     * (plan §4 R3) this is the documented seed assumption.
     * No-alloc audio path: only array copies and a saturating step; when no
     * re-target happened the arrays stay put and the output is
     * bit-identical to the pre-glide behavior. */
    float glide_cur[18];
    float glide_tgt[18];
    int eq_glide_active;
} EqManager;

void eq_manager_init(EqManager *em, float fs);
void eq_manager_set_mode(EqManager *em, int mode); // 0: Normal EQ, 1: Isolator
void eq_manager_set_gains(EqManager *em, float low, float mid, float high);
void eq_manager_process(EqManager *em, const Stereo *in, Stereo *out, int n);

#endif
