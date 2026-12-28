/* bfx_fx.h -- XDJ-AZ Beat-FX engine backed by universal FxCore.
 *
 * Software-based Beat FX (the EP147 app is player-only; the real XDJ-AZ DSP
 * lives in the hardware mixer, which the S905X board lacks). This engine owns
 * one Beat-FX unit on the master bus and dispatches to the FxCore effect
 * cores (echo/delay/reverb/flanger/phaser/filter/bitcrush/noise/gcomp).
 *
 * The FxCore delay pool is caller-supplied and allocated ONCE at init
 * (no audio-thread allocation). A type switch (bfx_fx_set, possibly on the
 * audio thread during a dsp_seq sync) is a zero-heap, zero-lock state reset.
 * Audio thread: no locks, no allocation, no logging.
 */
#ifndef BFX_FX_H
#define BFX_FX_H
#include <stdint.h>
#include "lab_common.h"
#include "fx_core.h"

/* Delay-pool float count for the master-bus unit: ~4.35 s stereo @44.1 kHz
 * (403200/44100 per channel after the 2-way L/R split), so 4-8 beat echoes
 * at 120 BPM do not silently exact-bypass. The caller allocates this once. */
#define BFX_FX_POOL_CAP 384000

/* Beat-FX type list. 18 ids keep the 1:1 XDJ-AZ native UI mapping intact
 * (bfx_native_map.h); each id resolves to a live FxType core.
 * The naming/labels still match the UI 1:1. */
enum {
  BFX_OFF = 0,
  BFX_ECHO,      /* 1  filtered echo / dub echo */
  BFX_DELAY,     /* 2  BPM-synced delay */
  BFX_REVERB,    /* 3  reverb */
  BFX_FLANGER,   /* 4  flanger */
  BFX_TRANSIENT, /* 5  gate/compression character */
  BFX_PITCH,     /* 6  pitch character (modulated delay) */
  BFX_SPIRAL,    /* 7  spiral sweep (modulated delay) */
  BFX_ROLL,      /* 8  roll (decimation character) */
  BFX_BACKSPIN,  /* 9  backspin (reversed-echo character) */
  BFX_REVROLL,   /* 10 reverse roll */
  /* 14 native XDJ-AZ UI types (kept so the 1:1 name mapping survives). */
  BFX_PING_PONG,   /* 11 ping-pong delay */
  BFX_HELIX,       /* 12 helix sweep */
  BFX_PHASER,      /* 13 allpass phaser */
  BFX_FILTER,      /* 14 filter */
  BFX_TRIP_FILTER, /* 15 triplet filter sweep */
  BFX_TRIP_ROLL,   /* 16 triplet roll */
  BFX_MOBIUS,      /* 17 mobius loop */
  BFX_FX_COUNT     /* 18 */
};

/* One Beat-FX unit. Allocate (and the delay pool) outside the audio thread;
 * init once at startup. The struct is embedded by value
 * (e.g. `static LabBfxFx g_bfx_fx` in audio_shim.c), so the complete
 * definition lives here, not an opaque tag. */
struct LabBfxFx {
  float fs;
  FxCore fx;     /* universal FxCore (state embedded; pool = fx.pool) */
  FxType ftype;  /* resolved FxType for the active BFX id */
  unsigned type; /* last accepted BFX_* */
  float last_bpm;
  int power_prev; /* B3: track power state for fade-out detection */
};
typedef struct LabBfxFx LabBfxFx;

/* BFX id -> FxType. BFX_OFF maps to FX_ECHO (idle core; the process path
 * dry-bypasses while type == BFX_OFF or power is off). */
FxType bfx_to_fxtype(unsigned type);

/* Recommended delay-pool float count for the master-bus unit at fs.
 * (The pool is caller-allocated once; FxCore only indexes into it.) */
int bfx_fx_pool_size(float fs);

/* Returns 1 on success. pool may be NULL (delay-based cores then
 * exact-bypass). */
int bfx_fx_init(LabBfxFx *b, float fs, float *pool, int cap);

/* Control OR audio thread: pick the effect. type >= BFX_FX_COUNT is
 * rejected (returns -1); otherwise a zero-heap core retype and returns 1. */
int bfx_fx_set(LabBfxFx *b, unsigned type);

/* Audio thread: n stereo frames; in and out may alias.
 * on = Beat-FX power 0/1, depth = wet/dry 0..1, beat_ms = current beat
 * length, bpm = source BPM (rate-dependent cores). */
void bfx_fx_process(LabBfxFx *b, const Stereo *in, Stereo *out, int n,
                    int on, float depth, uint32_t beat_ms, float bpm);

/* Clear effect / history / fade state; keep the last accepted type. */
int bfx_fx_reset(LabBfxFx *b);

/* B3: start fade-out envelope when BFX power goes off. */
void bfx_fx_off(LabBfxFx *b);

#endif /* BFX_FX_H */
