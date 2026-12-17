/* cfx_bank.c -- Clean Pioneer Sound Color FX bank layer.
 *
 * Clean implementation supporting 7 Pioneer Color FX types:
 * FILTER, SWEEP, NOISE, CRUSH, DUB ECHO, SPACE, GATE COMP.
 * Currently runs exact passthrough (dry) until Soundpipe-based cores are wired.
 * Audio thread: no locks, no allocation, no logging.
 */
#include "cfx_bank.h"
#include <string.h>

int cfx_bank_init(CfxBank *b, float fs, float *pool, int cap) {
  if (!b || fs <= 0.f)
    return -1;
  memset(b, 0, sizeof *b);
  b->fs = fs;
  b->pool = pool;
  b->cap = cap;
  b->cur = CFX_OFF;
  b->type = 0;
  b->color = 0.5f;
  b->param = 0.5f;
  return 1;
}

int cfx_bank_set(CfxBank *b, unsigned type, float color, float parameter) {
  if (!b)
    return -1;
  b->type = type;
  b->color = color;
  b->param = parameter;
  b->cur = (type < CFX_COUNT) ? (int)type : CFX_OFF;
  return 1;
}

void cfx_bank_process(CfxBank *b, const float *in, float *out, int n) {
  if (!b || n <= 0)
    return;
  /* Exact passthrough (dry) baseline */
  if (in != out)
    memcpy(out, in, (size_t)n * 2 * sizeof(float));
}

int cfx_bank_is_post(const CfxBank *b) {
  return b->cur == CFX_SPACE || b->cur == CFX_DUBECHO;
}

int cfx_bank_is_pre(const CfxBank *b) {
  return b->cur == CFX_FILTER || b->cur == CFX_GCOMP;
}
