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
typedef struct { float b0, b1, b2, a1, a2; } BiquadCoeff;

/* Single biquad stage state */
typedef struct {
    float x1, x2, y1, y2;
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

    // Normal EQ Stages (3 bands)
    EqBand low_shelf;
    EqBand mid_peak;
    EqBand high_shelf;

    // Isolator Stages (LR4: 4th order LP/HP pairs)
    // Low band = LP, Mid = HP+LP, High = HP
    BiquadState iso_lp1, iso_lp2;
    BiquadState iso_mid_hp1, iso_mid_hp2;
    BiquadState iso_mid_lp1, iso_mid_lp2;
    BiquadState iso_hp1, iso_hp2;

    float gain_l, gain_m, gain_h;
} EqManager;

void eq_manager_init(EqManager *em, float fs);
void eq_manager_set_mode(EqManager *em, int mode); // 0: EQ, 1: ISO
void eq_manager_set_gains(EqManager *em, float low, float mid, float high);
void eq_manager_process(EqManager *em, const Stereo *in, Stereo *out, int n);

#endif
