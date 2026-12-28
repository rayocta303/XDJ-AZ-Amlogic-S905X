/* cfx_bank.c -- Pioneer Sound Color FX bank backed by universal FxCore.
 *
 * Implements 7 standard Pioneer Color FX types:
 * FILTER, SWEEP, NOISE, CRUSH, DUB ECHO, SPACE, GATE COMP.
 *
 * The FxCore delay pool is caller-supplied and bound once at
 * cfx_bank_init; a type change (cfx_bank_set, possibly on the audio
 * thread during a dsp_seq sync) is a zero-heap, zero-lock state reset.
 * Audio thread: no locks, no allocation, no logging.
 */
#include "cfx_bank.h"
#include <math.h>
#include <string.h>

static FxType cfx_to_fxtype(int cfx_type) {
  switch (cfx_type) {
    case CFX_FILTER:  return FX_FILTER;
    case CFX_SWEEP:   return FX_FILTER;   /* swept bandpass == bipolar filter */
    case CFX_NOISE:   return FX_NOISE;
    case CFX_CRUSH:   return FX_BITCRUSH;
    case CFX_DUBECHO: return FX_ECHO;
    case CFX_SPACE:   return FX_REVERB;
    case CFX_GCOMP:   return FX_GCOMP;
    case CFX_OFF:
    default:          return FX_FILTER;
  }
}

int cfx_bank_init(CfxBank *b, float fs, float *pool, int cap) {
  if (!b || fs <= 0.f)
    return -1;
  memset(b, 0, sizeof *b);
  b->fs = fs;
  b->cur = CFX_OFF;
  b->type = 0;
  b->color = 0.5f;
  b->param = 0.5f;
  return fx_core_init(&b->fx, FX_FILTER, fs, pool, cap);
}

int cfx_bank_set(CfxBank *b, unsigned type, float color, float parameter) {
  if (!b)
    return -1;
  int new_cur = (type < CFX_COUNT) ? (int)type : CFX_OFF;
  if (new_cur != b->cur) {
    b->cur = new_cur;
    /* zero-heap retype: state reset + pool clear only (see fx_core.h) */
    fx_core_retype(&b->fx, cfx_to_fxtype(new_cur));
  }
  b->type = type;
  b->color = color;
  b->param = parameter;
  fx_core_set_params(&b->fx, color, parameter, b->fx.bpm);
  return 1;
}

void cfx_bank_process(CfxBank *b, const float *in, float *out, int n) {
  if (!b || n <= 0)
    return;

  if (b->cur == CFX_OFF) {
    if (in != out)
      memcpy(out, in, (size_t)n * 2 * sizeof(float));
    return;
  }

  /* COLOR 0.5 = exact bypass (neutral knob): bit-identical passthrough.
   * Without this, a type-active FX would still add wet signal / noise /
   * decimation at the neutral position. */
  if (fabsf(b->color - 0.5f) < 0.02f) {
    if (in != out)
      memcpy(out, in, (size_t)n * 2 * sizeof(float));
    return;
  }

  fx_core_process(&b->fx, (const Stereo *)in, (Stereo *)out, n);
}

int cfx_bank_is_post(const CfxBank *b) {
  return b->cur == CFX_SPACE || b->cur == CFX_DUBECHO;
}

int cfx_bank_is_pre(const CfxBank *b) {
  return b->cur == CFX_FILTER || b->cur == CFX_GCOMP;
}
