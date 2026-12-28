/* ctrl_router.c -- Controller-agnostic DSP-control publish layer.
 *
 * Owns the SHM writes that the audio shim (audio_shim.c) consumes on a
 * dsp_seq change: the mixer/EQ/Color-FX/Beat-FX control fields. A controller
 * driver (FLX6 today, FLX4 later) converts its own hardware and calls these
 * publishers; the router is the only place that touches the DSP control fields,
 * so a new controller needs no re-implementation of the SHM writes.
 *
 * The router borrows the caller's live SHM pointer (the controller still owns
 * the mmap). All publishers are control-thread only and are no-ops before
 * attach_shm().
 */
#include "ctrl_router.h"
#include <string.h>

static xdj_az_shared_t *s_shm = NULL;

void ctrl_router_attach_shm(xdj_az_shared_t *sh) { s_shm = sh; }

xdj_az_shared_t *ctrl_router_shm(void) { return s_shm; }

static void commit(void) { if (s_shm) s_shm->dsp_seq++; }

/* ---- Mixer ---- */

void ctrl_router_set_channel_gain(int ch, float gain) {
    if (!s_shm || ch < 0 || ch >= 4)
        return;
    s_shm->channel_gain[ch] = gain;
    commit();
}

void ctrl_router_set_crossfader(float pos) {
    if (!s_shm)
        return;
    s_shm->cross_position = pos;
    commit();
}

void ctrl_router_set_cross_assign(int ch, int8_t assign) {
    if (!s_shm || ch < 0 || ch >= 4)
        return;
    s_shm->cross_assign[ch] = assign;
    commit();
}

void ctrl_router_set_cue(int idx, int on) {
    if (!s_shm || idx < 0 || idx > 3)
        return;
    if (on)
        s_shm->cue_mask |= (uint8_t)(1u << idx);
    else
        s_shm->cue_mask &= (uint8_t)~(1u << idx);
    commit();
}

void ctrl_router_set_master_cue(int on) {
    if (!s_shm)
        return;
    if (on)
        s_shm->cue_mask |= 0x10u;
    else
        s_shm->cue_mask &= ~0x10u;
    commit();
}

void ctrl_router_set_master_gain(float g) {
    if (!s_shm)
        return;
    s_shm->master_gain = g;
    commit();
}

void ctrl_router_set_headphones_gain(float g) {
    if (!s_shm)
        return;
    s_shm->headphones_gain = g;
    commit();
}

void ctrl_router_set_cue_master_mix(float v) {
    if (!s_shm)
        return;
    s_shm->cue_master_mix = v;
    commit();
}

/* ---- 3-band EQ / Isolator ---- */

void ctrl_router_set_eq(int ch, int band, float v) {
    if (!s_shm || ch < 0 || ch >= 4)
        return;
    switch (band) {
    case 0: s_shm->eq_high[ch] = v; break;
    case 1: s_shm->eq_mid[ch] = v; break;
    case 2: s_shm->eq_low[ch] = v; break;
    default: return;
    }
    commit();
}

/* ---- Sound Color FX ---- */

void ctrl_router_publish_cfx(unsigned type) {
    if (!s_shm)
        return;
    for (int c = 0; c < 4; c++)
        s_shm->cfx_type[c] = (uint8_t)type;
    s_shm->cfx_bank = 0; /* flat 7-type model; bank field retired */
    commit();
}

void ctrl_router_set_cfx_color(int ch, float color) {
    if (!s_shm || ch < 0 || ch >= 4)
        return;
    s_shm->cfx_color[ch] = color;
    commit();
}

/* ---- DJM A9 Beat FX ---- */

void ctrl_router_set_bfx_type(unsigned type) {
    if (!s_shm)
        return;
    s_shm->bfx_type = (uint8_t)type;
    commit();
}

void ctrl_router_set_bfx_power(int on) {
    if (!s_shm)
        return;
    s_shm->bfx_power = on ? 1 : 0;
    commit();
}

void ctrl_router_set_bfx_depth(float depth) {
    if (!s_shm)
        return;
    s_shm->bfx_depth = depth;
    commit();
}

void ctrl_router_set_bfx_beat_ms(uint32_t beat_ms) {
    if (!s_shm)
        return;
    s_shm->bfx_beat_ms = beat_ms;
    commit();
}

void ctrl_router_set_bfx_channel(int ch) {
    if (!s_shm)
        return;
    s_shm->bfx_channel = (ch < 0) ? 4 : (ch > 4 ? 4 : (uint8_t)ch);
    commit();
}

void ctrl_router_set_bfx_active_rack(int rack) {
    if (!s_shm)
        return;
    s_shm->bfx_active_rack = (rack == 1) ? 1 : 0;
    commit();
}

void ctrl_router_set_bfx_beat_idx(int idx) {
    if (!s_shm)
        return;
    if (idx < 0) idx = 0;
    if (idx > 11) idx = 11;
    s_shm->bfx_beat_idx = (uint8_t)idx;
    commit();
}

void ctrl_router_set_bfx_bpm(uint16_t bpm_x10) {
    if (!s_shm)
        return;
    s_shm->bfx_bpm = bpm_x10;
    commit();
}

void ctrl_router_set_bfx_quantize(int on) {
    if (!s_shm)
        return;
    s_shm->bfx_quantize_on = on ? 1 : 0;
    commit();
}

void ctrl_router_set_bfx_pending(int on) {
    if (!s_shm)
        return;
    s_shm->bfx_pending_on = on ? 1 : 0;
    commit();
}

void ctrl_router_set_xfader_curve(int curve) {
    if (!s_shm)
        return;
    /* 0 = SHARP, 1 = MID (default, equal-power), 2 = MID_HALF. Matches
     * the rbp enum order recovered from SHM table names. */
    if (curve < 0) curve = 0;
    if (curve > 2) curve = 2;
    s_shm->xfader_curve = curve;
    commit();
}
