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

/* ---- Sound Color FX (RRMODS 13-effect bank, see cfx_bank.h) ---- */
void ctrl_router_publish_cfx(unsigned type, unsigned bank);  /* type = bank*4+slot */
void ctrl_router_set_cfx_color(int ch, float color);

/* ---- DJM A9 Beat FX (see bfx_fx.h) ---- */
void ctrl_router_set_bfx_type(unsigned type);                /* BFX_* registry */
void ctrl_router_set_bfx_power(int on);                      /* 0/1 engage gate */
void ctrl_router_set_bfx_depth(float depth);                  /* 0 dry .. 1 wet */
void ctrl_router_set_bfx_beat_ms(uint32_t beat_ms);          /* echo/roll/spin time */

#endif /* CTRL_ROUTER_H */
