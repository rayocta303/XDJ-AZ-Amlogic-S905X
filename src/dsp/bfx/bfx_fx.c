/* bfx_fx.c -- XDJ-AZ Beat-FX engine (DJM A9 effect list, software-based).
 *
 * Implements the engine declared in bfx_fx.h. One unit lives on the master
 * bus. Each DJM A9 type maps to a core:
 *
 *   Off        -> exact passthrough
 *   Echo       -> cfx_fecho   (filtered dub echo, BPM-synced)
 *   Delay      -> cfx_fecho   (short, lightly filtered)
 *   Reverb     -> cfx_space   (room / plate space)
 *   Flanger    -> cfx_zip     (beat-synced modulated delay)
 *   Transient  -> cfx_gcomp   (hit gate / compressor)
 *   Pitch      -> cfx_pitch   (resampling pitch shift)
 *   Spiral     -> cfx_csweep  (swept-band "spiral" filter)
 *   Roll       -> cfx_fecho   (rhythmic repeat, dense)
 *   Backspin   -> bfx_extra ring (mode 1)
 *   Rev Roll   -> bfx_extra ring (mode 2)
 *
 * The cfx cores are in-place safe (in and out may alias -- the same buffer the
 * caller already reuses) and rate-independent. Wet/dry is folded into the core's
 * own COLOR knob (neutral 0.5 = exact bit-identical bypass; the knob's 5 ms
 * chase gives the engage/disengage fade), so no separate dry/wet post-mix is
 * needed and aliasing is always correct. A caller-supplied delay pool serves the
 * memory-hungry cores; a too-small pool leaves that core exact-bypass.
 * Audio thread: no locks, no allocation, no logging.
 */
#include "bfx_fx.h"
#include "bfx_extra.h"
#include "cfx_dsp.h"
#include <string.h>

/* Per-type core kinds (the cfx cores, plus K_NONE for the ring-driven types).
 * The complete LabBfxFx struct lives in bfx_fx.h (embedded by value there). */
enum {
  K_NONE = -1,
  K_FECHO, K_SPACE, K_ZIP, K_GCOMP, K_PITCH, K_CSWEEP
};

int bfx_fx_pool_size(float fs) {
  int m = 0;
  int s;
  s = cfx_fecho_floats(fs); if (s > m) m = s;
  s = cfx_space_floats(fs); if (s > m) m = s;
  s = cfx_zip_floats(fs); if (s > m) m = s;
  s = cfx_pitch_floats(fs); if (s > m) m = s;
  return m;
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
  beat_extra_init();
  return 1;
}

/* Per-type signature: core kind + COLOR/PARAMETER knobs giving it character.
 * The cfx cores are exact-bypass at COLOR 0.5, so these fixed values are the
 * "full character" target that depth scales down toward 0.5. */
static void type_params(unsigned t, int *kind, float *color, float *param) {
  *kind = K_NONE;
  *color = 0.5f;
  *param = 0.0f;
  switch (t) {
  case BFX_ECHO:
    *kind = K_FECHO; *color = 0.70f; *param = 0.25f; break;
  case BFX_DELAY:
    *kind = K_FECHO; *color = 0.35f; *param = 0.10f; break;
  case BFX_REVERB:
    *kind = K_SPACE; *color = 0.65f; *param = 0.0f; break;
  case BFX_FLANGER:
    *kind = K_ZIP; *color = 0.70f; *param = 0.30f; break;
  case BFX_TRANSIENT:
    *kind = K_GCOMP; *color = 0.65f; *param = 0.20f; break;
  case BFX_PITCH:
    *kind = K_PITCH; *color = 0.65f; *param = 0.0f; break;
  case BFX_SPIRAL:
    *kind = K_CSWEEP; *color = 0.70f; *param = 0.10f; break;
  case BFX_ROLL:
  case BFX_TRIP_ROLL:
    *kind = K_FECHO; *color = 0.85f; *param = 0.35f; break;
  case BFX_PING_PONG:
    *kind = K_FECHO; *color = 0.60f; *param = 0.50f; break;
  case BFX_HELIX:
    *kind = K_PITCH; *color = 0.75f; *param = 0.20f; break;
  case BFX_PHASER:
    *kind = K_ZIP; *color = 0.55f; *param = 0.40f; break;
  case BFX_FILTER:
  case BFX_TRIP_FILTER:
    *kind = K_CSWEEP; *color = 0.50f; *param = 0.00f; break;
  case BFX_MOBIUS:
    *kind = K_CSWEEP; *color = 0.85f; *param = 0.50f; break;
  case BFX_BACKSPIN:
  case BFX_REVROLL:
  case BFX_OFF:
  default:
    break; /* ring-driven (bfx_extra) or passthrough */
  }
}

static void install(LabBfxFx *b, int kind, float color, float param) {
  float *m = b->pool;
  int cap = b->cap;
  b->kind = kind;
  b->sig_color = color;
  b->sig_param = param;
  /* Start every core dry (COLOR 0.5 = exact bypass); process() drives the
   * live COLOR from depth. Apply the fixed PARAMETER once, snapped. */
  switch (kind) {
  case K_FECHO:
    cfx_fecho_init(&b->fx.fecho, b->fs, 0.5f, m, cap);
    cfx_fecho_param(&b->fx.fecho, param, 1);
    break;
  case K_SPACE:
    cfx_space_init(&b->fx.space, b->fs, 0.5f, m, cap);
    cfx_space_param(&b->fx.space, param, 1);
    break;
  case K_ZIP:
    cfx_zip_init(&b->fx.zip, b->fs, 0.5f, m, cap);
    cfx_zip_param(&b->fx.zip, param, 1);
    break;
  case K_GCOMP:
    cfx_gcomp_init(&b->fx.gcomp, b->fs, 0.5f);
    cfx_gcomp_param(&b->fx.gcomp, param, 1);
    break;
  case K_PITCH:
    cfx_pitch_init(&b->fx.pitch, b->fs, 0.5f, m, cap);
    cfx_pitch_param(&b->fx.pitch, param, 1);
    break;
  case K_CSWEEP:
    cfx_csweep_init(&b->fx.csweep, b->fs, 0.5f);
    cfx_csweep_param(&b->fx.csweep, param, 1);
    break;
  case K_NONE:
  default:
    break;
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
  /* Backspin / Rev Roll ride the shared bfx_extra ring; the cfx cores are
   * idle for those. Every other type idles the ring. */
  beat_extra_set_mode(type == BFX_BACKSPIN ? 1 : type == BFX_REVROLL ? 2 : 0);
  install(b, kind, color, param);
  return 1;
}

/* Live COLOR knob for a cfx core: lerp neutral (0.5, dry) -> signature by
 * eff_depth. eff_depth = 0 when power is off -> exact bypass; the core's own
 * 5 ms knob chase smooths the on/off transition. */
static void set_cfx(LabBfxFx *b, float live_color) {
  switch (b->kind) {
  case K_FECHO: cfx_fecho_set(&b->fx.fecho, live_color); break;
  case K_SPACE: cfx_space_set(&b->fx.space, live_color); break;
  case K_ZIP:   cfx_zip_set(&b->fx.zip, live_color); break;
  case K_GCOMP: cfx_gcomp_set(&b->fx.gcomp, live_color); break;
  case K_PITCH: cfx_pitch_set(&b->fx.pitch, live_color); break;
  case K_CSWEEP: cfx_csweep_set(&b->fx.csweep, live_color); break;
  default: break;
  }
}

void bfx_fx_process(LabBfxFx *b, const Stereo *in, Stereo *out, int n,
                    int on, float depth, uint32_t beat_ms, float bpm) {
  if (!b || !in || !out || n <= 0)
    return;
  if (depth < 0.f)
    depth = 0.f;
  if (depth > 1.f)
    depth = 1.f;

  /* Backspin / Rev Roll ride the shared bfx_extra ring (its own dry/wet fade). */
  if (b->type == BFX_BACKSPIN || b->type == BFX_REVROLL) {
    beat_extra_feed(in, n);
    beat_extra_run(in, out, n, on, depth, beat_ms);
    return;
  }

  /* cfx cores: in-place, wet/dry folded into the COLOR knob. */
  float *tin = (float *)in;
  float *tout = (float *)out;
  float eff = on ? depth : 0.0f;
  float live = 0.5f + (b->sig_color - 0.5f) * eff;
  if (b->kind != K_NONE)
    set_cfx(b, live);
  if (bpm != b->last_bpm) {
    b->last_bpm = bpm;
    switch (b->kind) {
    case K_FECHO: cfx_fecho_bpm(&b->fx.fecho, bpm); break;
    case K_ZIP: cfx_zip_bpm(&b->fx.zip, bpm); break;
    case K_GCOMP: cfx_gcomp_bpm(&b->fx.gcomp, bpm); break;
    default: break; /* space/pitch/csweep are rate-independent */
    }
  }
  switch (b->kind) {
  case K_FECHO: cfx_fecho_process(&b->fx.fecho, tin, tout, n); break;
  case K_SPACE: cfx_space_process(&b->fx.space, tin, tout, n); break;
  case K_ZIP: cfx_zip_process(&b->fx.zip, tin, tout, n); break;
  case K_GCOMP: cfx_gcomp_process(&b->fx.gcomp, tin, tout, n); break;
  case K_PITCH: cfx_pitch_process(&b->fx.pitch, tin, tout, n); break;
  case K_CSWEEP: cfx_csweep_process(&b->fx.csweep, tin, tout, n); break;
  case K_NONE:
  default:
    if (tin != tout)
      memcpy(tout, tin, (size_t)n * 2 * sizeof(float));
    break;
  }
}

int bfx_fx_reset(LabBfxFx *b) {
  if (!b)
    return -1;
  int kind;
  float color, param;
  type_params(b->type, &kind, &color, &param);
  install(b, kind, color, param);
  return 1;
}
