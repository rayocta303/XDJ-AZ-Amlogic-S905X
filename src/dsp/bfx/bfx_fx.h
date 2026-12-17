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

/* Beat-FX type list. 18 ids keep the 1:1 XDJ-AZ native UI mapping intact
 * (bfx_native_map.h); only BFX_ECHO has a live DSP core. Every other id is a
 * dry passthrough (the effect DSP was stripped for being buggy/mismatched) --
 * the naming/labels still match the UI, they just produce no audible effect. */
enum {
  BFX_OFF = 0,
  BFX_ECHO,      /* 1  filtered echo / dub echo (the ONLY live effect) */
  BFX_DELAY,     /* 2  dry */
  BFX_REVERB,    /* 3  dry */
  BFX_FLANGER,   /* 4  dry */
  BFX_TRANSIENT, /* 5  dry */
  BFX_PITCH,     /* 6  dry */
  BFX_SPIRAL,    /* 7  dry */
  BFX_ROLL,      /* 8  dry */
  BFX_BACKSPIN,  /* 9  dry */
  BFX_REVROLL,   /* 10 dry */
  /* 14 native XDJ-AZ UI types (kept so the 1:1 name mapping survives). */
  BFX_PING_PONG,    /* 11 dry */
  BFX_HELIX,        /* 12 dry */
  BFX_PHASER,       /* 13 dry */
  BFX_FILTER,       /* 14 dry */
  BFX_TRIP_FILTER,  /* 15 dry */
  BFX_TRIP_ROLL,    /* 16 dry */
  BFX_MOBIUS,       /* 17 dry */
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
    cfx_fecho fecho; /* the only live Beat-FX core after the DSP strip */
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
