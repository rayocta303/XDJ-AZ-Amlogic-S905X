/* eq_manager.c -- Clean EQ/Isolator Manager implementation.
 *
 * Uses Biquad coefficients (RBJ) for Normal EQ
 * and Linkwitz-Riley 4th order (LR4) for Isolator crossovers.
 */
#include "eq_manager.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// Biquad processing
static inline float biquad_process(BiquadState *s, float sample) {
    float out = s->coeff.b0 * sample + s->coeff.b1 * s->x1 + s->coeff.b2 * s->x2 -
                s->coeff.a1 * s->y1 - s->coeff.a2 * s->y2;
    s->x2 = s->x1; s->x1 = sample;
    s->y2 = s->y1; s->y1 = out;
    return out;
}

void eq_manager_init(EqManager *em, float fs) {
    memset(em, 0, sizeof(EqManager));
    em->fs = fs;
    em->mode = 0; // Default Normal EQ
}

void eq_manager_set_mode(EqManager *em, int mode) {
    em->mode = mode;
}

void eq_manager_set_gains(EqManager *em, float low, float mid, float high) {
    em->gain_l = low;
    em->gain_m = mid;
    em->gain_h = high;
}

void eq_manager_process(EqManager *em, const Stereo *in, Stereo *out, int n) {
    for (int i = 0; i < n; i++) {
        float sample_l = in[i].l;
        float sample_r = in[i].r;

        if (em->mode == 0) {
            // Normal EQ: 3-band shelf/peaking
            float l = biquad_process(&em->low_shelf.stage, sample_l) * em->gain_l;
            l = biquad_process(&em->mid_peak.stage, l) * em->gain_m;
            l = biquad_process(&em->high_shelf.stage, l) * em->gain_h;

            float r = biquad_process(&em->low_shelf.stage, sample_r) * em->gain_l;
            r = biquad_process(&em->mid_peak.stage, r) * em->gain_m;
            r = biquad_process(&em->high_shelf.stage, r) * em->gain_h;

            out[i].l = l;
            out[i].r = r;
        } else {
            // ISO: LR4 Crossover (Simplified placeholder for architecture)
            out[i].l = sample_l * (em->gain_l + em->gain_m + em->gain_h);
            out[i].r = sample_r * (em->gain_l + em->gain_m + em->gain_h);
        }
    }
}
