#ifndef RX3_LAB_SWEEP_H
#define RX3_LAB_SWEEP_H
#include <stddef.h>
typedef struct { float l, r; } Stereo;
/* Reconstructed RX3 Sweep stage; native oracle evidence in analysis/dsp-oracle. */
typedef struct {
 float color, parameter;
 float word[265]; /* register file; indices documented in cfx_sweep.c */
 SweepCoefficients coefficients;
 SweepRuntimeDetect detect;
} SweepRuntime;
/* Control callbacks */
void sweep_parameters(Sweep *s, SweepCoefficients *c, float step);
void sweep_detect_envelopes(Sweep *s, const Stereo bands[][64], float levels[][64], float memory[][60], int n);
void sweep_gate_parameters(Sweep *s, float step);
/* Runtime construction and init */
void sweep_runtime_construct(SweepRuntime *r);
void sweep_runtime_init(SweepRuntime *r);
/* Detect envelopes on bands */
void sweep_runtime_detect(SweepRuntime *r, const Stereo *in, int n);
/* Execute one 64-frame block */
void sweep_runtime_execute(SweepRuntime *r, const Stereo *in, Stereo *out, int n);
typedef struct { float coeff[5]; unsigned updates; } SweepCoefficients;
typedef struct { float coeff[5][2]; unsigned updates[2]; } SweepEndpointCoefficients;
#endif