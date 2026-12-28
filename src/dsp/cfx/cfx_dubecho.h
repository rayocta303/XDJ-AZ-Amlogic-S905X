#ifndef RX3_LAB_DUB_ECHO_H
#define RX3_LAB_DUB_ECHO_H
#include <stddef.h>
typedef struct { float l, r; } Stereo;
/* Reconstructed RX3 Dub Echo stage; native oracle evidence in analysis/dsp-oracle. */
typedef struct {
 float color, parameter;
 float word[165]; /* register file; indices documented in cfx_dubecho.c */
 Stereo buffer[64]; /* scratch for mixing */
 unsigned length[2]; /* ring buffer lengths */
 unsigned write[2]; /* ring buffer write pointers */
} DubEcho;
/* Control callbacks */
void dub_color(DubEcho *s);
void dub_parameter(DubEcho *s);
void dub_feedback(DubEcho *s);
void dub_calculate(DubEcho *s);
/* Runtime construction (coefficients, defaults) */
void dub_runtime_construct(DubRuntime *r, const float c[4][5]);
void dub_runtime_init(DubRuntime *r);
/* Execute one 64-frame block */
void dub_runtime_execute(DubRuntime *r, const Stereo *in, Stereo *out, int n);
void dub_runtime_default(DubRuntime *r);
#endif