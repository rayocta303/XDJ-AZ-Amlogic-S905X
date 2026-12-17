/* cfx_bank.h -- XDJ-AZ Color FX bank layer.
 *
 * Standalone Color FX bank structure supporting 7 Pioneer Color FX types:
 * 1. FILTER (Low Pass / High Pass)
 * 2. SWEEP
 * 3. NOISE
 * 4. CRUSH
 * 5. DUB ECHO
 * 6. SPACE
 * 7. GATE COMP
 *
 * Control-thread entry point: cfx_bank_set. Audio-thread: cfx_bank_process.
 * No locks, no allocation, no logging on the audio path.
 */
#ifndef CFX_BANK_H
#define CFX_BANK_H
#include <stdint.h>
#include "lab_common.h"

/* Pioneer Sound Color FX Types (7 standard choices) */
enum {
  CFX_OFF = 0,
  CFX_FILTER,    /* 1: Low Pass / High Pass Filter */
  CFX_SWEEP,     /* 2: Swept bandpass */
  CFX_NOISE,     /* 3: Noise generator */
  CFX_CRUSH,     /* 4: Bitcrush / decimation */
  CFX_DUBECHO,   /* 5: Dub Echo */
  CFX_SPACE,     /* 6: Reverb / Space */
  CFX_GCOMP,     /* 7: Gate Compressor */
  CFX_COUNT
};

typedef struct CfxBank {
  float fs;
  float *pool;
  int cap;
  int cur;  /* CFX_* currently selected (CFX_OFF = passthrough) */
  unsigned type;
  float color, param;
} CfxBank;

int cfx_bank_init(CfxBank *b, float fs, float *pool, int cap);
int cfx_bank_set(CfxBank *b, unsigned type, float color, float parameter);
void cfx_bank_process(CfxBank *b, const float *in, float *out, int n);
int cfx_bank_is_post(const CfxBank *b);
int cfx_bank_is_pre(const CfxBank *b);

#endif
