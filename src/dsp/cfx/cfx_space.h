#ifndef RX3_LAB_SPACE_H
#define RX3_LAB_SPACE_H
#include <stddef.h>
typedef struct { float l, r; } Stereo;
/* Reconstructed RX3 Space stage; native oracle evidence in analysis/dsp-oracle. */
typedef struct {
 float color, parameter;
 float word[165]; /* register file; indices documented in cfx_space.c */
 Stereo buffer[64]; /* scratch for mixing */
 unsigned length[2]; /* ring buffer lengths */
 unsigned write[2]; /* ring buffer write pointers */
} SpaceRuntime;
/* Control callbacks */
int space_on(Space *s);
int space_off(Space *s);
/* Runtime construction (coefficients, defaults) */
void space_construct(SpaceRuntime *r, const float c[4][5]);
void space_init(SpaceRuntime *r);
/* Execute one 64-frame block */
void space_execute(SpaceRuntime *r, const Stereo *in, Stereo *out, int n);
void space_default(SpaceRuntime *r);
#endif