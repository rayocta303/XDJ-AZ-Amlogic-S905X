/* ctrl_router.h -- Controller-agnostic DSP-control publish layer.
 *
 * The XDJ-AZ pipeline is: [controller] -> shared memory -> [audio_shim DSP].
 * The controller-specific half (FLX6 subucom frames / MIDI / LEDs, in
 * flx6_bridge.c) and this DSP-control half are kept apart so a different
 * controller (FLX4, ...) can publish the exact same controls without
 * re-implementing the SHM writes.
 *
 * Every publisher writes the SHM control fields that the audio shim reads on a
 * dsp_seq change, and bumps dsp_seq. All are no-ops until attach_shm() is
 * called. Call on the control thread only (the audio thread never writes SHM).
 */
#ifndef CTRL_ROUTER_H
#define CTRL_ROUTER_H
#include <stdint.h>
#include "xdj_az_shm.h"

/* Hand the controller's live SHM pointer to the router. The caller still owns
 * the mmap; this just lets the router publish to it. */
void ctrl_router_attach_shm(xdj_az_shared_t *sh);
xdj_az_shared_t *ctrl_router_shm(void);

/* ---- Mixer ---- */
void ctrl_router_set_channel_gain(int ch, float gain);        /* ch 0..3 */
void ctrl_router_set_crossfader(float pos);                   /* 0..1 */
void ctrl_router_set_cross_assign(int ch, int8_t assign);     /* -1 A, 0 THRU, 1 B */
void ctrl_router_set_cue(int idx, int on);                   /* idx 0..3 */
void ctrl_router_set_master_cue(int on);
void ctrl_router_set_master_gain(float g);                   /* 0..1 */
void ctrl_router_set_headphones_gain(float g);               /* 0..1 */
void ctrl_router_set_cue_master_mix(float v);                /* 0 CUE .. 1 MASTER */

/* ---- 3-band EQ / Isolator ---- */
/* band: 0 = High, 1 = Mid, 2 = Low; v in 0..1 (0.5 = 0 dB). */
void ctrl_router_set_eq(int ch, int band, float v);

/* ---- Sound Color FX (flat 7-type Pioneer list, see cfx_bank.h) ---- */
void ctrl_router_publish_cfx(unsigned type);  /* CFX_OFF..CFX_GCOMP */
void ctrl_router_set_cfx_color(int ch, float color);

/* ---- DJM A9 Beat FX (see bfx_fx.h) ---- */
void ctrl_router_set_bfx_type(unsigned type);                /* BFX_* registry */
void ctrl_router_set_bfx_power(int on);                      /* 0/1 engage gate */
void ctrl_router_set_bfx_depth(float depth);                  /* 0 dry .. 1 wet */
void ctrl_router_set_bfx_beat_ms(uint32_t beat_ms);          /* echo/roll/spin time */
/* Channel insert the global FX routes into: 0..3 = CH1..4 strip, >=4 (or 4)
 * = MASTER. Stored in SHM for Phase-2 routing; the LED/CH-SELECT row is
 * driven separately over the MOSI frame. */
void ctrl_router_set_bfx_channel(int ch);                     /* 0..3 strip, 4 master */
/* Which FLX6 FX Unit (rack) last engaged the global FX: 0 or 1. */
void ctrl_router_set_bfx_active_rack(int rack);               /* 0/1 */
/* Selected beat-fraction index (0..8 into the 1/16..16 table). */
void ctrl_router_set_bfx_beat_idx(int idx);                   /* 0..11, glass 12-preset ladder */
/* Live panel FX-AUTO BPM (x10); 0 = invalid -> engine falls back to 120. */
void ctrl_router_set_bfx_bpm(uint16_t bpm_x10);
/* Quantize latch (on = FX engages at the next beat grid). */
void ctrl_router_set_bfx_quantize(int on);                    /* 0/1 */
/* FX engage queued, waiting for the beat grid (cleared by the audio thread). */
void ctrl_router_set_bfx_pending(int on);                     /* 0/1 */
/* Crossfader curve: 0=SHARP, 1=MID (default, equal-power), 2=MID_HALF. */
void ctrl_router_set_xfader_curve(int curve);

#endif /* CTRL_ROUTER_H */
