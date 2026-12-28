/* bfx_fx.c -- XDJ-AZ Beat-FX engine backed by universal FxCore.
 *
 * 21-id registry, each id resolving to a FxCore effect.
 * The FxCore delay pool is caller-supplied and bound once at init;
 * a type switch is a zero-heap, zero-lock state reset, safe on the
 * audio thread. Audio thread: no locks, no allocation, no logging.
 */
#include "bfx_fx.h"
#include <string.h>
#include <math.h>

FxType bfx_to_fxtype(unsigned type) {
  switch (type) {
  case BFX_ECHO:
    return FX_ECHO;
  case BFX_DELAY:
  case BFX_PING_PONG:
  case BFX_ROLL:
  case BFX_BACKSPIN:
  case BFX_REVROLL:
  case BFX_TRIP_ROLL:
  case BFX_QUANTIZED_ROLL:
  case BFX_QUANTIZED_SLIP:
    return FX_DELAY;
  case BFX_REVERB:
    return FX_REVERB;
  case BFX_FLANGER:
  case BFX_PITCH:
  case BFX_SPIRAL:
  case BFX_HELIX:
  case BFX_BACKSPIN_MOD:
    return FX_FLANGER;
  case BFX_PHASER:
  case BFX_MOBIUS:
    return FX_PHASER;
  case BFX_FILTER:
  case BFX_TRIP_FILTER:
    return FX_FILTER;
  case BFX_TRANSIENT:
    return FX_GCOMP;
  case BFX_OFF:
  default:
    return FX_OFF;
  }
}

int bfx_fx_pool_size(float fs) {
  (void)fs;
  return BFX_FX_POOL_CAP; /* ~4.35 s stereo @44.1 kHz; see bfx_fx.h */
}

int bfx_fx_init(LabBfxFx *b, float fs, float *pool, int cap) {
  if (!b || fs <= 0.f)
    return -1;
  memset(b, 0, sizeof *b);
  b->fs = fs;
  b->type = BFX_OFF;
  b->ftype = FX_OFF;
  b->last_bpm = 120.0f;
  b->power_prev = 1;  /* B3: start with power on for edge detection */
  b->quantize.last_beat_ms = 500; /* default 120 BPM quarter */
  return fx_core_init(&b->fx, FX_OFF, fs, pool, cap);
}

int bfx_fx_set(LabBfxFx *b, unsigned type) {
  if (!b || type >= BFX_FX_COUNT)
    return -1;
  b->type = type;
  b->ftype = bfx_to_fxtype(type);
  /* zero-heap retype: state reset + pool clear only (see fx_core.h)
   * fx_core_retype now sets envelope to fade-in (engage). */
  fx_core_retype(&b->fx, (unsigned)b->ftype);

  /* Reset LFO for the new type */
  b->lfo.lfo_current = 0.0f;
  b->lfo.lfo_count = 0;
  return 1;
}

void bfx_fx_off(LabBfxFx *b) {
  if (!b) return;
  /* Long fade-out: BEAT_EFFECT_SMOOTHING_TIME_LONG ≈ 1499 ms */
  fx_core_set_envelope(&b->fx, 0.0f, 1.499f);
}

void bfx_fx_lfo_set(LabBfxFx *b, unsigned type, float freq_hz, float depth) {
  if (!b || type >= BFX_FX_COUNT) return;
  /* frequency to step conversion: step = (freq * 2 * PI) / fs */
  b->lfo.lfo_step = (freq_hz * 6.283185307f) / b->fs;
  b->lfo.lfo_target = depth;
}

void bfx_fx_quantize_set(LabBfxFx *b, unsigned mode, uint32_t beat_ms) {
  if (!b) return;
  b->quantize.quantize_mode = mode;
  b->quantize.last_beat_ms = beat_ms;
}

void bfx_fx_process(LabBfxFx *b, const Stereo *in, Stereo *out, int n,
                    int on, float depth, uint32_t beat_ms, float bpm,
                    float lfo_depth) {
  if (!b || !in || !out || n <= 0)
    return;

  /* Handle power-off with fade-out envelope. */
  if (!on && b->power_prev) {
    bfx_fx_off(b);
  }
  b->power_prev = on;

  /* If power is off and envelope is at 0 (or very close), exact-bypass. */
  if (!on && b->fx.env_gain <= 0.001f) {
    if (in != out)
      memcpy(out, in, (size_t)n * 2 * sizeof(float));
    return;
  }

  /* Off type or fully dry -> exact passthrough (only if envelope is done). */
  if (b->type == BFX_OFF || depth <= 0.001f) {
    if (in != out)
      memcpy(out, in, (size_t)n * 2 * sizeof(float));
    return;
  }

  if (depth > 1.0f) depth = 1.0f;
  if (lfo_depth > 1.0f) lfo_depth = 1.0f;

  /* Modulate LFO if step is set */
  float modulation = 0.0f;
  if (b->lfo.lfo_step > 0.0f) {
    /* Triangle LFO emulation like RX3 */
    b->lfo.lfo_current += b->lfo.lfo_step * (float)n;
    if (b->lfo.lfo_current > 6.283185307f) b->lfo.lfo_current -= 6.283185307f;
    modulation = sinf(b->lfo.lfo_current) * lfo_depth;
  }

  /* Apply modulation to parameter (0.5 is neutral) */
  float parameter = 0.5f + modulation * 0.5f;
  if (parameter < 0.0f) parameter = 0.0f;
  if (parameter > 1.0f) parameter = 1.0f;

  /* wet/dry -> FxCore color: depth 0 -> 0.5 (dry), 1 -> 1.0 (fully wet). */
  fx_core_set_params(&b->fx, 0.5f + 0.5f * depth, parameter,
                     (bpm > 20.0f && bpm < 300.0f) ? bpm : 120.0f);
  b->last_bpm = bpm;
  (void)beat_ms;
  fx_core_process(&b->fx, in, out, n);
}

int bfx_fx_reset(LabBfxFx *b) {
  if (!b)
    return -1;
  int ret = bfx_fx_set(b, b->type);
  b->power_prev = 1;  /* B3: reset power tracking */
  return ret;
}