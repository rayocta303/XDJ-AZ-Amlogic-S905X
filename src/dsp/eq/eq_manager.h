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

    float gain_l, gain_m, gain_h;
} EqManager;

void eq_manager_init(EqManager *em, float fs);
void eq_manager_set_mode(EqManager *em, int mode); // 0: Normal EQ, 1: Isolator
void eq_manager_set_gains(EqManager *em, float low, float mid, float high);
void eq_manager_process(EqManager *em, const Stereo *in, Stereo *out, int n);

#endif
