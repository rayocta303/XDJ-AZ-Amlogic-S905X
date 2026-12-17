/* cfx_bank.c -- XDJ-AZ Color FX bank: one live RRMODS effect core per channel.
 *
 * Wraps the portable cfx_dsp.h cores behind the CfxBank control/audio API the
 * DSP graph and audio shim use. Each bank holds every core type in a union but
 * only the selected kind is live; install() re-initializes a core only when the
 * kind changes so the running effect keeps its state. The 13-effect bank
 * layout and type encoding are documented in cfx_bank.h. Delay-line memory is
 * one caller-supplied pool shared by all cores (a too-small pool leaves that
 * core exact-bypass). Audio thread: no locks, no allocation, no logging.
 */
#include "cfx_bank.h"
#include "cfx_dsp.h"
#include <string.h>

/* The CfxBank type (and its CfxAny union) is defined in cfx_bank.h so that
 * dsp_graph.h can embed `CfxBank bank[4]` by value. */
enum {
  EF_OFF = 0,
  EF_SWEEP, EF_SPACE, EF_NOISE,
  EF_CRUSH, EF_JET, EF_GCOMP, EF_TREM,
  EF_ZIP, EF_CSWEEP, EF_VOWEL, EF_PITCH,
  EF_FECHO,
  EF_N
};

/* Bank layout (4 buttons per bank; type = bank*4 + slot, slot 0 = Off):
 *  bank 0: Off  Sweep  Space  Noise
 *  bank 1: Off  Crush  Jet    GComp
 *  bank 2: Off  Trem   Zip    CSweep
 *  bank 3: Off  Vowel  Pitch  FEcho
 *  type 16: Noise+ (cfx_noise at PARAMETER full, noisier band) */
static int kind_for(unsigned type) {
  if (type == 16)
    return EF_NOISE;
  if (type > 15)
    return EF_OFF;
  int bank = (int)(type / 4), slot = (int)(type % 4);
  if (slot == 0)
    return EF_OFF;
  switch (bank) {
  case 0:
    return slot == 1 ? EF_SWEEP : slot == 2 ? EF_SPACE : EF_NOISE;
  case 1:
    return slot == 1 ? EF_CRUSH : slot == 2 ? EF_JET : EF_GCOMP;
  case 2:
    return slot == 1 ? EF_TREM : slot == 2 ? EF_ZIP : EF_CSWEEP;
  case 3:
    return slot == 1 ? EF_VOWEL : slot == 2 ? EF_PITCH : EF_FECHO;
  default:
    return EF_OFF;
  }
}

static int wants_post(int k) {
  return k == EF_SPACE || k == EF_ZIP || k == EF_PITCH || k == EF_FECHO;
}
static int wants_pre(int k) { return k == EF_SWEEP || k == EF_GCOMP; }

/* FLX6 COLOR knob (0..1) drives only the filter side of the sweep core.
 * The stock core uses knob < 0.5 as a transient hit-gate (choppy by
 * design); the port wants a pure frequency modifier, so remap the whole
 * knob onto the 0.5..1.0 bandpass half: 0 = neutral passthrough, 1 =
 * full mid band. Wrapper-only change; the GPL core is untouched. */
static float sweep_color(float c) { return 0.5f + 0.5f * c; }

int cfx_bank_init(CfxBank *b, float fs, float *pool, int cap) {
  if (!b || fs <= 0.f)
    return -1;
  memset(b, 0, sizeof *b);
  b->fs = fs;
  b->pool = pool;
  b->cap = cap;
  b->kind = -1;
  b->cur = EF_OFF;
  b->type = 0;
  b->color = 0.5f;
  b->param = 0.5f;
  return 1;
}

static void install(CfxBank *b, int k) {
  if (k == b->kind)
    return; /* already installed this struct; keep its state */
  b->kind = k;
  if (k == EF_OFF) {
    b->cur = EF_OFF;
    return;
  }
  float *m = b->pool;
  int cap = b->cap;
  switch (k) {
  case EF_CRUSH:
    cfx_crush_init(&b->fx.crush, b->fs, b->color);
    break;
  case EF_SWEEP:
    cfx_sweep_init(&b->fx.sweep, b->fs, sweep_color(b->color));
    break;
  case EF_SPACE:
    cfx_space_init(&b->fx.space, b->fs, b->color, m, cap);
    break;
  case EF_NOISE:
    cfx_noise_init(&b->fx.noise, b->fs, b->color);
    break;
  case EF_PITCH:
    cfx_pitch_init(&b->fx.pitch, b->fs, b->color, m, cap);
    break;
  case EF_JET:
    cfx_jet_init(&b->fx.jet, b->fs, b->color, m, cap);
    break;
  case EF_GCOMP:
    cfx_gcomp_init(&b->fx.gcomp, b->fs, b->color);
    break;
  case EF_FECHO:
    cfx_fecho_init(&b->fx.fecho, b->fs, b->color, m, cap);
    break;
  case EF_TREM:
    cfx_trem_init(&b->fx.trem, b->fs, b->color);
    break;
  case EF_ZIP:
    cfx_zip_init(&b->fx.zip, b->fs, b->color, m, cap);
    break;
  case EF_CSWEEP:
    cfx_csweep_init(&b->fx.csweep, b->fs, b->color);
    break;
  case EF_VOWEL:
    cfx_vowel_init(&b->fx.vowel, b->fs, b->color);
    break;
  }
  b->cur = k;
}

int cfx_bank_set(CfxBank *b, unsigned type, float color, float parameter) {
  if (!b)
    return -1;
  int k = kind_for(type);
  b->type = type;
  b->color = color;
  b->param = parameter;
  install(b, k);
  /* Noise+ (type 16) forces PARAMETER to full for the noisier band. */
  float p = (type == 16) ? 1.0f : parameter;
  switch (k) {
  case EF_CRUSH:
    cfx_crush_set(&b->fx.crush, color);
    cfx_crush_param(&b->fx.crush, p, 1);
    break;
  case EF_SWEEP:
    cfx_sweep_set(&b->fx.sweep, sweep_color(color));
    cfx_sweep_param(&b->fx.sweep, p, 1);
    break;
  case EF_SPACE:
    cfx_space_set(&b->fx.space, color);
    cfx_space_param(&b->fx.space, p, 1);
    break;
  case EF_NOISE:
    cfx_noise_set(&b->fx.noise, color);
    cfx_noise_param(&b->fx.noise, p, 1);
    break;
  case EF_PITCH:
    cfx_pitch_set(&b->fx.pitch, color);
    cfx_pitch_param(&b->fx.pitch, p, 1);
    break;
  case EF_JET:
    cfx_jet_set(&b->fx.jet, color);
    cfx_jet_param(&b->fx.jet, p, 1);
    break;
  case EF_GCOMP:
    cfx_gcomp_set(&b->fx.gcomp, color);
    cfx_gcomp_param(&b->fx.gcomp, p, 1);
    break;
  case EF_FECHO:
    cfx_fecho_set(&b->fx.fecho, color);
    cfx_fecho_param(&b->fx.fecho, p, 1);
    break;
  case EF_TREM:
    cfx_trem_set(&b->fx.trem, color);
    cfx_trem_param(&b->fx.trem, p, 1);
    break;
  case EF_ZIP:
    cfx_zip_set(&b->fx.zip, color);
    cfx_zip_param(&b->fx.zip, p, 1);
    break;
  case EF_CSWEEP:
    cfx_csweep_set(&b->fx.csweep, color);
    cfx_csweep_param(&b->fx.csweep, p, 1);
    break;
  case EF_VOWEL:
    cfx_vowel_set(&b->fx.vowel, color);
    cfx_vowel_param(&b->fx.vowel, p, 1);
    break;
  }
  return 1;
}

void cfx_bank_process(CfxBank *b, const float *in, float *out, int n) {
  if (!b || n <= 0)
    return;
  switch (b->cur) {
  case EF_CRUSH:
    cfx_crush_process(&b->fx.crush, in, out, n);
    break;
  case EF_SWEEP:
    cfx_sweep_process(&b->fx.sweep, in, out, n);
    break;
  case EF_SPACE:
    cfx_space_process(&b->fx.space, in, out, n);
    break;
  case EF_NOISE:
    cfx_noise_process(&b->fx.noise, in, out, n);
    break;
  case EF_PITCH:
    cfx_pitch_process(&b->fx.pitch, in, out, n);
    break;
  case EF_JET:
    cfx_jet_process(&b->fx.jet, in, out, n);
    break;
  case EF_GCOMP:
    cfx_gcomp_process(&b->fx.gcomp, in, out, n);
    break;
  case EF_FECHO:
    cfx_fecho_process(&b->fx.fecho, in, out, n);
    break;
  case EF_TREM:
    cfx_trem_process(&b->fx.trem, in, out, n);
    break;
  case EF_ZIP:
    cfx_zip_process(&b->fx.zip, in, out, n);
    break;
  case EF_CSWEEP:
    cfx_csweep_process(&b->fx.csweep, in, out, n);
    break;
  case EF_VOWEL:
    cfx_vowel_process(&b->fx.vowel, in, out, n);
    break;
  case EF_OFF:
  default:
    memcpy(out, in, (size_t)n * 2 * sizeof(float));
    break;
  }
}

int cfx_bank_is_post(const CfxBank *b) { return wants_post(b->cur); }
int cfx_bank_is_pre(const CfxBank *b)  { return wants_pre(b->cur); }
