#ifndef RX3_LAB_NOISE_H
#define RX3_LAB_NOISE_H
#include <stddef.h>
typedef struct { float l, r; } Stereo;
/* Reconstructed RX3 Noise stage; native oracle evidence in analysis/dsp-oracle. */
typedef struct {
 float color, parameter;
 float noise_gain;
 float res_target, res_step;
 float mix_target, mix_step;
 unsigned inv_block;
 unsigned current, target;
 unsigned seed[2];
 Stereo feedback_gain;
 NoiseFilter filter;
} Noise;
/* Control callbacks */
void noise_color(Noise *s);
void noise_coeff(int index, float *v);
void noise_calc(Noise *s, NoiseFilter *filter);
/* Initialization */
void noise_init(Noise *s, NoiseFilter *f);
/* Process one 64-frame block */
void noise_execute(Noise *s, NoiseFilter *f, const Stereo *input, Stereo *out, unsigned n);
#endif