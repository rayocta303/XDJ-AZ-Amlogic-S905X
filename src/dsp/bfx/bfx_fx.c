/* bfx_fx.c -- XDJ-AZ Beat-FX engine (Echo only, all other DSP stripped).
 *
 * Implements the Echo core on the master bus. Every other BFX type falls
 * through to exact passthrough (dry) because the other effect cores were
 * removed per user request (buggy/mismatched). The 18-id native registry
 * is preserved so the UI names and control packets still map 1:1.
 * Audio thread: no locks, no allocation, no logging.
 */
#include "bfx_fx.h"
#include "cfx_dsp.h"
#include <string.h>

enum {
  K_NONE = -1,
  K_FECHO
};

int bfx_fx_pool_size(float fs) {
  return cfx_fecho_floats(fs);
}

int bfx_fx_init(LabBfxFx *b, float fs, float *pool, int cap) {
  if (!b || fs <= 0.f)
    return -1;
  memset(b, 0, sizeof *b);
  b->fs = fs;
  b->pool = pool;
  b->cap = cap;
  b->kind = K_NONE;
  b->type = BFX_OFF;
  b->sig_color = 0.5f;
  b->sig_param = 0.0f;
  b->last_bpm = 0.f;
  return 1;
}

static void type_params(unsigned t, int *kind, float *color, float *param) {
  *kind = K_NONE;
  *color = 0.5f;
  *param = 0.0f;
  if (t == BFX_ECHO) {
    *kind = K_FECHO;
    *color = 0.70f;
    *param = 0.25f;
  }
}

static void install(LabBfxFx *b, int kind, float color, float param) {
  b->kind = kind;
  b->sig_color = color;
  b->sig_param = param;
  if (kind == K_FECHO) {
    cfx_fecho_init(&b->fx.fecho, b->fs, 0.5f, b->pool, b->cap);
    cfx_fecho_param(&b->fx.fecho, param, 1);
  }
  b->last_bpm = 0.f;
}

int bfx_fx_set(LabBfxFx *b, unsigned type) {
  if (!b || type >= BFX_FX_COUNT)
    return -1;
  int kind;
  float color, param;
  type_params(type, &kind, &color, &param);
  b->type = type;
  install(b, kind, color, param);
  return 1;
}

void bfx_fx_process(LabBfxFx *b, const Stereo *in, Stereo *out, int n,
                    int on, float depth, uint32_t beat_ms, float bpm) {
  if (!b || !in || !out || n <= 0)
    return;
  if (depth < 0.f) depth = 0.f;
  if (depth > 1.f) depth = 1.f;

  float *tin = (float *)in;
  float *tout = (float *)out;

  if (b->kind == K_FECHO) {
    float eff = on ? depth : 0.0f;
    float live = 0.5f + (b->sig_color - 0.5f) * eff;
    cfx_fecho_set(&b->fx.fecho, live);
    if (bpm != b->last_bpm) {
      b->last_bpm = bpm;
      cfx_fecho_bpm(&b->fx.fecho, bpm);
    }
    (void)beat_ms;
    cfx_fecho_process(&b->fx.fecho, tin, tout, n);
  } else {
    if (tin != tout)
      memcpy(tout, tin, (size_t)n * 2 * sizeof(float));
  }
}

int bfx_fx_reset(LabBfxFx *b) {
  if (!b) return -1;
  int kind;
  float color, param;
  type_params(b->type, &kind, &color, &param);
  install(b, kind, color, param);
  return 1;
}
