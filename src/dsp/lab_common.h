/* Shared primitives for the reconstructed RX3/RR DSP modules.
 * Stereo (interleaved-l float pair) and the bit-accurate IIR recurrence used
 * by the channel EQ/isolator tables and (historically) the CFX filter stages.
 */
#ifndef LAB_COMMON_H
#define LAB_COMMON_H
#include <stddef.h>

typedef struct { float l, r; } Stereo;

/* coefficient order b0,b1,b2,a1,a2; history order older,newer.
 * Inputs and outputs must not alias. Caller validates finite coefficients.
 * An independently written recurrence derived from the inspected instruction
 * data flow; this is not the CFX Filter wrapper or its coefficient generator. */
void iir_reconstructed(const Stereo *, Stereo *, const Stereo *, Stereo *, Stereo *, size_t);

#endif
