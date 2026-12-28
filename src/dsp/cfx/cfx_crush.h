#ifndef RX3_LAB_CRUSH_H
#define RX3_LAB_CRUSH_H
#include <stddef.h>
typedef struct { float l, r; } Stereo;
/* Reconstructed RX3 Crush stage; native oracle evidence in analysis/dsp-oracle. */
typedef struct {
 float color, parameter;
 float color_step, param_step;
 float blend;
 int mode, held, flip;
 unsigned count;
 float feedback;
 short dirty;
 Stereo history[4];
} Crush;
/* Color FX control callbacks */
void crush_color(Crush *s);
void crush_parameter(Crush *s);
void crush_coeff(Crush *s, int c);
void crush_init(Crush *s);
/* Process one block (64 frames) */
void crush_execute(Crush *s, const Stereo *in, Stereo *out, unsigned n);
#endif