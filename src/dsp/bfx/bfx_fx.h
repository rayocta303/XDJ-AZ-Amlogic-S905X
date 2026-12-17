/* bfx_fx.h -- XDJ-AZ Beat-FX engine: DJM A9 effect list as a pluggable registry.
 *
 * Software-based Beat FX (the EP147 app is player-only; the real XDJ-AZ DSP
 * lives in the hardware mixer, which the S905X board lacks). This engine owns
 * one Beat-FX unit on the master bus and dispatches to a set of effect cores:
 *
 *   0 Off, 1 Echo, 2 Delay, 3 Reverb, 4 Flanger, 5 Transient, 6 Pitch,
 *   7 Spiral, 8 Roll, 9 Backspin, 10 Rev Roll.
 *
 * Cores reuse the portable RRMODS `cfx_dsp.h` DSP where it fits (Reverb=Space,
 * Flanger=Zip, Transient=Gate/Comp, Pitch, Spiral=Classic Sweep, Echo=Filter
 * Echo) plus small dedicated ring cores (Delay, Roll) and the `bfx_extra`
 * ring algorithm (Backspin / Rev Roll). All cores are plain C, no libm,
 * rate-independent, caller-supplied delay pool (a too-small pool leaves that
 * core exact-bypass). Audio thread: no locks, no allocation, no logging.
 */
#ifndef BFX_FX_H
#define BFX_FX_H
#include <stdint.h>
#include "lab_common.h"
#include "cfx_dsp.h"

/* Delay-pool float count to allocate for one unit (covers the four
 * memory-hungry cores; only one is ever live at a time, so a single
 * buffer of this size serves all of them). ~1.5 MB, sized to hold a
 * multi-beat tail (up to ~4 s stereo @44.1 kHz) so 4-8 beat echoes at
 * 120 BPM do not silently exact-bypass. This is the wrapper's allocation
 * constant; the GPL DSP cores (cfx_dsp.h) are untouched. */
#define BFX_FX_POOL_CAP 384000

/* DJM A9 Beat-FX type list (+ 14 native XDJ-AZ extension types). */
enum {
  BFX_OFF = 0,
  BFX_ECHO,     /* 1  filtered echo / dub echo */
  BFX_DELAY,    /* 2  short fixed delay        */
  BFX_REVERB,   /* 3  reverb (space)           */
  BFX_FLANGER,  /* 4  flanger (modulated delay)*/
  BFX_TRANSIENT,/* 5  transient gate/comp      */
  BFX_PITCH,    /* 6  pitch                    */
  BFX_SPIRAL,   /* 7  spiral (classic sweep)   */
  BFX_ROLL,     /* 8  roll (repeat beat)      */
  BFX_BACKSPIN, /* 9  backspin (extra)         */
  BFX_REVROLL,  /* 10 rev roll (extra)         */
  /* 14 Native XDJ-AZ Direct Mapping Types */
  BFX_PING_PONG,    /* 11 ping pong delay */
  BFX_HELIX,        /* 12 helix swept pitch/reverb */
  BFX_PHASER,       /* 13 phaser filter */
  BFX_FILTER,       /* 14 biquad lpf/hpf filter */
  BFX_TRIP_FILTER,  /* 15 triplet lpf/hpf filter */
  BFX_TRIP_ROLL,    /* 16 triplet loop roll */
  BFX_MOBIUS,       /* 17 continuous frequency sweep */
  BFX_FX_COUNT      /* 18 */
};

/* One Beat-FX unit. Allocate (and the delay pool) outside the audio thread.
 * Pool float count is `bfx_fx_pool_size(fs)`; init once at startup. The
 * struct is embedded by value (e.g. `static LabBfxFx g_bfx_fx` in
 * audio_shim.c), so the complete definition lives here, not an opaque tag. */
struct LabBfxFx {
  float fs;
  float *pool;
  int cap;
  union {
    cfx_fecho fecho;
    cfx_space space;
    cfx_zip zip;
    cfx_gcomp gcomp;
    cfx_pitch pitch;
    cfx_csweep csweep;
  } fx;
  int kind;      /* K_* last installed, K_NONE */
  unsigned type; /* last accepted BFX_* */
  float sig_color; /* signature COLOR knob (0..1) giving the type its character */
  float sig_param; /* signature PARAMETER knob (-1..1) */
  float last_bpm;
};
typedef struct LabBfxFx LabBfxFx;

/* Delay-pool float count for one unit at fs (max of the memory-hungry cores). */
int bfx_fx_pool_size(float fs);

/* Returns 1 on success. pool may be NULL (memory-hungry cores then bypass). */
int bfx_fx_init(LabBfxFx *b, float fs, float *pool, int cap);

/* Control thread: pick the effect. type < 0 or >= BFX_FX_COUNT is rejected
 * (returns -1); otherwise installs that core and returns 1. The 8 cfx cores
 * start fresh (engage fade reset); Backspin/RevRoll switch the extra ring. */
int bfx_fx_set(LabBfxFx *b, unsigned type);

/* Audio thread: n interleaved-free stereo frames; in and out may alias.
 * on = Beat-FX power 0/1 (drives the engage fade), depth = wet/dry 0..1,
 * beat_ms = current beat length (echo/roll time + spin/roll length), bpm =
 * source BPM (rate-dependent cores). */
void bfx_fx_process(LabBfxFx *b, const Stereo *in, Stereo *out, int n,
                    int on, float depth, uint32_t beat_ms, float bpm);

/* Clear effect / history / fade state; keep the last accepted type. */
int bfx_fx_reset(LabBfxFx *b);

#endif /* BFX_FX_H */
