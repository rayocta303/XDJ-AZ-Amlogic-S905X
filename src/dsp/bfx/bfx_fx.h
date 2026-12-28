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
/* Expanded registry: 21 ids covering RX3 15-type + AZ native extensions
 * (LFO-modulated, quantized, and FX not in original 18-id set). */
#ifndef BFX_FX_H
#define BFX_FX_H
#include <stdint.h>
#include "lab_common.h"
#include "fx_core.h"

/* Delay-pool float count for the master-bus unit: ~4.35 s stereo @44.1 kHz
 * (403200/44100 per channel after the 2-way L/R split), so 4-8 beat echoes
 * at 120 BPM do not silently exact-bypass. The caller allocates this once. */
#define BFX_FX_POOL_CAP 384000

/* Beat-FX type list. Covers:
 * - 18 original XDJ-AZ native UI types (1:1 mapping with bfx_native_map.h)
 * - +3 RX3-extended types with LFO/modulation (Spiral, Helix, Phaser LFO)
 * - +2 quantized types (Quantized Roll, Quantized Slip Roll)
 * - Total: 21 ids keeping the 1:1 name mapping intact. */
enum {
  BFX_OFF = 0,
  BFX_ECHO,        /* 1  filtered echo / dub echo */
  BFX_DELAY,       /* 2  BPM-synced delay */
  BFX_REVERB,      /* 3  reverb */
  BFX_FLANGER,     /* 4  flanger (with 2nd LFO time/gain) */
  BFX_TRANSIENT,   /* 5  gate/compression character */
  BFX_PITCH,       /* 6  pitch character (modulated delay) */
  BFX_SPIRAL,      /* 7  spiral sweep (modulated delay + LFO pitch) */
  BFX_ROLL,        /* 8  roll (decimation character) */
  BFX_BACKSPIN,    /* 9  backspin (reversed-echo character) */
  BFX_REVROLL,     /* 10 reverse roll */
  /* 14 native XDJ-AZ UI types (kept so the 1:1 name mapping survives). */
  BFX_PING_PONG,   /* 11 ping-pong delay */
  BFX_HELIX,       /* 12 helix sweep */
  BFX_PHASER,      /* 13 allpass phaser (with 2nd LFO) */
  BFX_FILTER,      /* 14 filter (with 2nd LFO) */
  BFX_TRIP_FILTER, /* 15 triplet filter sweep */
  BFX_TRIP_ROLL,   /* 16 triplet roll */
  BFX_MOBIUS,      /* 17 mobius loop */
  /* 4 extensions beyond original 18-id set: */
  BFX_QUANTIZED_ROLL,   /* 18 roll with BPM-quantize */
  BFX_QUANTIZED_SLIP,   /* 19 slip roll with BPM-quantize */
  BFX_BACKSPIN_MOD,     /* 20 backspin with LFO modulation */
  BFX_FX_COUNT          /* 21 */
};

/* FxType resolved from BFX id, for FxCore dispatch.
 * Off maps to FX_ECHO (idle core; process path dry-bypasses while type == BFX_OFF). */
typedef enum {
  FX_OFF,
  FX_ECHO,
  FX_DELAY,
  FX_REVERB,
  FX_FLANGER,     /* supports 2nd LFO */
  FX_TRANSIENT,
  FX_PITCH,
  FX_SPIRAL,      /* LFO-modulated delay */
  FX_ROLL,
  FX_BACKSPIN,
  FX_REVROLL,
  FX_PING_PONG,
  FX_HELIX,       /* LFO-modulated sweep */
  FX_PHASER,      /* allpass with 2nd LFO */
  FX_FILTER,      /* IIR filter with 2nd LFO */
  FX_TRIP_FILTER,
  FX_TRIP_ROLL,
  FX_MOBIUS,
  FX_QUANTIZED_ROLL,  /* roll + beat-quantize */
  FX_QUANTIZED_SLIP,  /* slip roll + beat-quantize */
  FX_BACKSPIN_MOD     /* backspin + LFO mod */
} FxType;

/* One Beat-FX unit. Allocate (and the delay pool) outside the audio thread;
 * init once at startup. The struct is embedded by value
 * (e.g. `static LabBfxFx g_bfx_fx` in audio_shim.c), so the complete
 * definition lives here, not an opaque tag. */
struct LabBfxFx {
  float fs;
  FxType ftype;   /* resolved FxType for the active BFX id */
  unsigned type;  /* last accepted BFX_* */
  float last_bpm;
  int power_prev; /* track power state for fade-out detection */
  /* LFO state for modulated effects (Flanger, Phaser, Filter, Spiral, Helix) */
  struct { float lfo_step; float lfo_target; float lfo_current; unsigned lfo_count; } lfo;
  /* Quantize state for quantized effects */
  struct { uint32_t last_beat_ms; unsigned quantize_mode; } quantize;
};
typedef struct LabBfxFx LabBfxFx;

/* BFX id -> FxType conversion. BFX_OFF maps to FX_ECHO (idle core). */
FxType bfx_to_fxtype(unsigned type);

/* Recommended delay-pool float count for the master-bus unit at fs. */
int bfx_fx_pool_size(float fs);

/* Returns 1 on success. pool may be NULL (delay-based cores then
 * exact-bypass). */
int bfx_fx_init(LabBfxFx *b, float fs, float *pool, int cap);

/* Control OR audio thread: pick the effect. type >= BFX_FX_COUNT is
 * rejected (returns -1); otherwise a zero-heap core retype and returns 1. */
int bfx_fx_set(LabBfxFx *b, unsigned type);

/* Audio thread: n stereo frames; in and out may alias.
 * on = Beat-FX power 0/1, depth = wet/dry 0..1, beat_ms = current beat
 * length, bpm = source BPM (rate-dependent cores).
 * LFO control: lfo_depth 0..1 modulates the effect's LFO; if lfo_depth==0
 * the effect runs in exact-bypass mode (no modulation). */
void bfx_fx_process(LabBfxFx *b, const Stereo *in, Stereo *out, int n,
                    int on, float depth, uint32_t beat_ms, float bpm,
                    float lfo_depth);

/* Clear effect / history / fade state; keep the last accepted type. */
int bfx_fx_reset(LabBfxFx *b);

/* B3: start fade-out envelope when BFX power goes off. */
void bfx_fx_off(LabBfxFx *b);

/* Set LFO phase/parameters for a given BFX type. Called from control thread
 * or at block boundary; safe to call from audio thread as zero-heap. */
void bfx_fx_lfo_set(LabBfxFx *b, unsigned type, float lfo_freq_hz, float lfo_depth);

/* Set quantize parameters. Called from control thread. */
void bfx_fx_quantize_set(LabBfxFx *b, unsigned mode, uint32_t beat_ms);

#endif /* BFX_FX_H */