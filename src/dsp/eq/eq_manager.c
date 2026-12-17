/* eq_manager.c -- Clean EQ/Isolator Manager implementation.
 *
 * Uses Biquad coefficients (RBJ Cookbook formulas) for Normal EQ
 * and Linkwitz-Riley 4th order (LR4) crossover for Isolator mode.
 */
#include "eq_manager.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846f
#endif

/* Standard inline helper for processing one sample through a biquad stage */
static inline float biquad_process_sample(BiquadState *s, float sample, int channel) {
    float *x1 = (channel == 0) ? &s->x1_l : &s->x1_r;
    float *x2 = (channel == 0) ? &s->x2_l : &s->x2_r;
    float *y1 = (channel == 0) ? &s->y1_l : &s->y1_r;
    float *y2 = (channel == 0) ? &s->y2_l : &s->y2_r;

    float out = s->coeff.b0 * sample + s->coeff.b1 * (*x1) + s->coeff.b2 * (*x2) -
                s->coeff.a1 * (*y1) - s->coeff.a2 * (*y2);

    *x2 = *x1; *x1 = sample;
    *y2 = *y1; *y1 = out;
    return out;
}

/* Clear filter memory states */
static void biquad_reset(BiquadState *s) {
    s->x1_l = s->x2_l = s->y1_l = s->y2_l = 0.0f;
    s->x1_r = s->x2_r = s->y1_r = s->y2_r = 0.0f;
}

/* =========================================================================
 * RBJ (Robert Bristow-Johnson) Filter Coefficient Calculations
 * ========================================================================= */

static void calc_low_shelf(BiquadCoeff *c, float freq, float gain_db, float fs) {
    if (fabsf(gain_db) < 0.01f) {
        c->b0 = 1.0f; c->b1 = 0.0f; c->b2 = 0.0f; c->a1 = 0.0f; c->a2 = 0.0f;
        return;
    }
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * M_PI * freq / fs;
    float cosw0 = cosf(w0);
    float sinw0 = sinf(w0);
    float S = 1.0f; // shelf slope parameter
    float alpha = sinw0 / 2.0f * sqrtf((A + 1.0f / A) * (1.0f / S - 1.0f) + 2.0f);
    float two_sqrtA_alpha = 2.0f * sqrtf(A) * alpha;

    float a0 = (A + 1.0f) + (A - 1.0f) * cosw0 + two_sqrtA_alpha;
    c->b0 = (A * ((A + 1.0f) - (A - 1.0f) * cosw0 + two_sqrtA_alpha)) / a0;
    c->b1 = (2.0f * A * ((A - 1.0f) - (A + 1.0f) * cosw0)) / a0;
    c->b2 = (A * ((A + 1.0f) - (A - 1.0f) * cosw0 - two_sqrtA_alpha)) / a0;
    c->a1 = (-2.0f * ((A - 1.0f) + (A + 1.0f) * cosw0)) / a0;
    c->a2 = ((A + 1.0f) + (A - 1.0f) * cosw0 - two_sqrtA_alpha) / a0;
}

static void calc_high_shelf(BiquadCoeff *c, float freq, float gain_db, float fs) {
    if (fabsf(gain_db) < 0.01f) {
        c->b0 = 1.0f; c->b1 = 0.0f; c->b2 = 0.0f; c->a1 = 0.0f; c->a2 = 0.0f;
        return;
    }
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * M_PI * freq / fs;
    float cosw0 = cosf(w0);
    float sinw0 = sinf(w0);
    float S = 1.0f;
    float alpha = sinw0 / 2.0f * sqrtf((A + 1.0f / A) * (1.0f / S - 1.0f) + 2.0f);
    float two_sqrtA_alpha = 2.0f * sqrtf(A) * alpha;

    float a0 = (A + 1.0f) - (A - 1.0f) * cosw0 + two_sqrtA_alpha;
    c->b0 = (A * ((A + 1.0f) + (A - 1.0f) * cosw0 + two_sqrtA_alpha)) / a0;
    c->b1 = (-2.0f * A * ((A - 1.0f) + (A + 1.0f) * cosw0)) / a0;
    c->b2 = (A * ((A + 1.0f) + (A - 1.0f) * cosw0 - two_sqrtA_alpha)) / a0;
    c->a1 = (2.0f * ((A - 1.0f) - (A + 1.0f) * cosw0)) / a0;
    c->a2 = ((A + 1.0f) - (A - 1.0f) * cosw0 - two_sqrtA_alpha) / a0;
}

static void calc_peaking(BiquadCoeff *c, float freq, float gain_db, float Q, float fs) {
    if (fabsf(gain_db) < 0.01f) {
        c->b0 = 1.0f; c->b1 = 0.0f; c->b2 = 0.0f; c->a1 = 0.0f; c->a2 = 0.0f;
        return;
    }
    float A = powf(10.0f, gain_db / 40.0f);
    float w0 = 2.0f * M_PI * freq / fs;
    float cosw0 = cosf(w0);
    float sinw0 = sinf(w0);
    float alpha = sinw0 / (2.0f * Q);

    float a0 = 1.0f + alpha / A;
    c->b0 = (1.0f + alpha * A) / a0;
    c->b1 = (-2.0f * cosw0) / a0;
    c->b2 = (1.0f - alpha * A) / a0;
    c->a1 = (-2.0f * cosw0) / a0;
    c->a2 = (1.0f - alpha / A) / a0;
}

/* 2nd-order Butterworth LP/HP for LR4 (LR4 = cascade of two 2nd-order Butterworth filters, Q=1/sqrt(2)=0.7071) */
static void calc_butterworth_lp(BiquadCoeff *c, float freq, float fs) {
    float w0 = 2.0f * M_PI * freq / fs;
    float cosw0 = cosf(w0);
    float sinw0 = sinf(w0);
    float alpha = sinw0 / (2.0f * 0.7071067811865475f);

    float a0 = 1.0f + alpha;
    c->b0 = ((1.0f - cosw0) / 2.0f) / a0;
    c->b1 = (1.0f - cosw0) / a0;
    c->b2 = ((1.0f - cosw0) / 2.0f) / a0;
    c->a1 = (-2.0f * cosw0) / a0;
    c->a2 = (1.0f - alpha) / a0;
}

static void calc_butterworth_hp(BiquadCoeff *c, float freq, float fs) {
    float w0 = 2.0f * M_PI * freq / fs;
    float cosw0 = cosf(w0);
    float sinw0 = sinf(w0);
    float alpha = sinw0 / (2.0f * 0.7071067811865475f);

    float a0 = 1.0f + alpha;
    c->b0 = ((1.0f + cosw0) / 2.0f) / a0;
    c->b1 = (-(1.0f + cosw0)) / a0;
    c->b2 = ((1.0f + cosw0) / 2.0f) / a0;
    c->a1 = (-2.0f * cosw0) / a0;
    c->a2 = (1.0f - alpha) / a0;
}

/* Helper to convert linear control [0..1] to dB gain.
 * Knob at 0.5 = 0 dB.
 * Range: 0.0 -> -26 dB (EQ) or -inf/kill (ISO); 1.0 -> +6 dB
 */
static float gain_to_db(float gain_norm, int is_iso) {
    if (gain_norm <= 0.001f) {
        return is_iso ? -100.0f : -26.0f;
    }
    if (gain_norm < 0.5f) {
        // [0..0.5] maps to [-26 dB..0 dB] for EQ, [-60 dB..0 dB] for ISO
        float min_db = is_iso ? -60.0f : -26.0f;
        return min_db * (1.0f - gain_norm * 2.0f);
    } else {
        // [0.5..1.0] maps to [0 dB..+6 dB]
        return 6.0f * (gain_norm - 0.5f) * 2.0f;
    }
}

/* =========================================================================
 * Public API
 * ========================================================================= */

void eq_manager_init(EqManager *em, float fs) {
    memset(em, 0, sizeof(EqManager));
    em->fs = fs > 0.0f ? fs : 44100.0f;
    em->mode = 0; // Default Normal EQ

    em->low_shelf.freq = 150.0f;
    em->mid_peak.freq = 1000.0f;
    em->high_shelf.freq = 3500.0f;

    em->gain_l = 0.5f;
    em->gain_m = 0.5f;
    em->gain_h = 0.5f;

    // Calculate initial LR4 crossover coefficients
    // Crossover 1: 300 Hz
    BiquadCoeff lp300, hp300;
    calc_butterworth_lp(&lp300, 300.0f, em->fs);
    calc_butterworth_hp(&hp300, 300.0f, em->fs);

    em->iso_low_lp1.coeff = lp300;
    em->iso_low_lp2.coeff = lp300;
    em->iso_rest_hp1.coeff = hp300;
    em->iso_rest_hp2.coeff = hp300;

    // Crossover 2: 3000 Hz
    BiquadCoeff lp3000, hp3000;
    calc_butterworth_lp(&lp3000, 3000.0f, em->fs);
    calc_butterworth_hp(&hp3000, 3000.0f, em->fs);

    em->iso_mid_lp1.coeff = lp3000;
    em->iso_mid_lp2.coeff = lp3000;
    em->iso_high_hp1.coeff = hp3000;
    em->iso_high_hp2.coeff = hp3000;

    // Calculate initial Normal EQ coefficients
    eq_manager_set_gains(em, 0.5f, 0.5f, 0.5f);
}

void eq_manager_set_mode(EqManager *em, int mode) {
    if (em->mode != mode) {
        em->mode = mode;
        biquad_reset(&em->low_shelf.stage);
        biquad_reset(&em->mid_peak.stage);
        biquad_reset(&em->high_shelf.stage);

        biquad_reset(&em->iso_low_lp1);
        biquad_reset(&em->iso_low_lp2);
        biquad_reset(&em->iso_rest_hp1);
        biquad_reset(&em->iso_rest_hp2);
        biquad_reset(&em->iso_mid_lp1);
        biquad_reset(&em->iso_mid_lp2);
        biquad_reset(&em->iso_high_hp1);
        biquad_reset(&em->iso_high_hp2);
    }
}

void eq_manager_set_gains(EqManager *em, float low, float mid, float high) {
    em->gain_l = low;
    em->gain_m = mid;
    em->gain_h = high;

    if (em->mode == 0) {
        // Normal EQ mode: calculate biquad shelf/peaking filters
        float low_db = gain_to_db(low, 0);
        float mid_db = gain_to_db(mid, 0);
        float high_db = gain_to_db(high, 0);

        em->low_shelf.gain_db = low_db;
        em->mid_peak.gain_db = mid_db;
        em->high_shelf.gain_db = high_db;

        calc_low_shelf(&em->low_shelf.stage.coeff, em->low_shelf.freq, low_db, em->fs);
        calc_peaking(&em->mid_peak.stage.coeff, em->mid_peak.freq, mid_db, 1.0f, em->fs);
        calc_high_shelf(&em->high_shelf.stage.coeff, em->high_shelf.freq, high_db, em->fs);
    }
}

void eq_manager_process(EqManager *em, const Stereo *in, Stereo *out, int n) {
    if (!em || !in || !out || n <= 0) return;

    if (em->mode == 0) {
        /* Normal EQ: 3 biquad filters in series */
        for (int i = 0; i < n; i++) {
            // Left channel
            float l = biquad_process_sample(&em->low_shelf.stage, in[i].l, 0);
            l = biquad_process_sample(&em->mid_peak.stage, l, 0);
            l = biquad_process_sample(&em->high_shelf.stage, l, 0);

            // Right channel
            float r = biquad_process_sample(&em->low_shelf.stage, in[i].r, 1);
            r = biquad_process_sample(&em->mid_peak.stage, r, 1);
            r = biquad_process_sample(&em->high_shelf.stage, r, 1);

            out[i].l = l;
            out[i].r = r;
        }
    } else {
        /* Isolator mode: LR4 Crossover Split -> Apply linear gains -> Sum */
        float g_l = (em->gain_l <= 0.001f) ? 0.0f : powf(10.0f, gain_to_db(em->gain_l, 1) / 20.0f);
        float g_m = (em->gain_m <= 0.001f) ? 0.0f : powf(10.0f, gain_to_db(em->gain_m, 1) / 20.0f);
        float g_h = (em->gain_h <= 0.001f) ? 0.0f : powf(10.0f, gain_to_db(em->gain_h, 1) / 20.0f);

        for (int i = 0; i < n; i++) {
            for (int ch = 0; ch < 2; ch++) {
                float sample = (ch == 0) ? in[i].l : in[i].r;

                // Split 1 @ 300 Hz into Low and Rest
                float low_part = biquad_process_sample(&em->iso_low_lp1, sample, ch);
                low_part = biquad_process_sample(&em->iso_low_lp2, low_part, ch);

                float rest_part = biquad_process_sample(&em->iso_rest_hp1, sample, ch);
                rest_part = biquad_process_sample(&em->iso_rest_hp2, rest_part, ch);

                // Split 2 @ 3000 Hz on Rest into Mid and High
                float mid_part = biquad_process_sample(&em->iso_mid_lp1, rest_part, ch);
                mid_part = biquad_process_sample(&em->iso_mid_lp2, mid_part, ch);

                float high_part = biquad_process_sample(&em->iso_high_hp1, rest_part, ch);
                high_part = biquad_process_sample(&em->iso_high_hp2, high_part, ch);

                // Apply gains and sum bands
                float final_sample = low_part * g_l + mid_part * g_m + high_part * g_h;

                if (ch == 0) out[i].l = final_sample;
                else         out[i].r = final_sample;
            }
        }
    }
}
