/* fx_core.c -- Universal Soundpipe FX implementation for XDJ-AZ.
 *
 * 9 effect cores, zero allocation in the audio thread:
 *  - FX_ECHO:     delay line with feedback
 *  - FX_DELAY:    fixed/BPM-synced delay line
 *  - FX_REVERB:   Schroeder-style comb reverb tank
 *  - FX_FLANGER:  LFO-modulated delay line
 *  - FX_PHASER:   allpass cascade with LFO
 *  - FX_FILTER:   continuous LPF<->HPF biquad (0.5 neutral)
 *  - FX_BITCRUSH: bit reduction & sample-and-hold decimation
 *  - FX_NOISE:    additive white-noise generator
 *  - FX_GCOMP:    gain compression / limiter
 *
 * Small per-effect state is embedded in FxCore; the large stereo delay pool
 * is caller-supplied and allocated once at init. A type switch (fx_core_retype)
 * is a plain state reset -- no malloc, no locks, no I/O on the audio path.
 *
 * B1/B6: 2nd-order triangle LFO per class (FILTER/FLANGER/PHASER) with
 * SAFE_LFO_LIMIT clamp and first-order gain smoothing.
 * B3: engage/off fade envelope (first-order, block-aligned).
 */
#include "fx_core.h"
#include <string.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Per-channel delay-length cap when no caller pool is supplied (delay-based
 * cores then exact-bypass). With a pool, the length is fx->cap/2 per channel. */
#define FX_POOL_LEN(fx) ((fx)->cap / 2)

/* Block size = 64 frames @ 44.1 kHz = 1.451 ms. Used for envelope smoothing.
 * This is compile-time; the DSP graph enforces 64-frame blocks. */
#define BLOCK_FRAMES 64
#define BLOCK_TIME_S (64.0f / 44100.0f)  /* ~0.001451 s */

/* First-order smoothing coefficient from time constant (seconds). */
static inline float smoothing_coef(float tau_s) {
    if (tau_s <= 0.0f) return 1.0f;
    float x = -BLOCK_TIME_S / tau_s;
    return 1.0f - expf(x);
}

/* Triangle wave: phase in [0, 2π) -> [-1, 1] triangle. */
static inline float tri_lfo(float phase) {
    float p = phase * 0.15915494309189535f;  /* 1/(2π) */
    p -= floorf(p);                           /* frac */
    return 2.0f * fabsf(p * 2.0f - 1.0f) - 1.0f;
}

/* B1: compute 2nd LFO frequency (Hz) and target gain from param (0..1)
 * and FX class. Only FILTER/FLANGER/PHASER use 2nd LFO; others get 0. */
static void fx_update_lfo2(FxCore *fx) {
    fx->lfo2_freq = 0.0f;
    fx->lfo2_gain_target = 0.0f;

    switch (fx->type) {
    case FX_FILTER: {
        /* Period 10–100 ms -> freq 100–10 Hz. Map param 0..1 to period. */
        float period_ms = FILTER_2NDLFO_MAX_MS - fx->param * (FILTER_2NDLFO_MAX_MS - FILTER_2NDLFO_MIN_MS);
        fx->lfo2_freq = 1000.0f / period_ms;
        fx->lfo2_gain_target = SAFE_LFO_LIMIT;
        break;
    }
    case FX_FLANGER: {
        /* Period 11–100 ms -> freq ~91–10 Hz. */
        float period_ms = FLANGER_2NDLFO_MAX_MS - fx->param * (FLANGER_2NDLFO_MAX_MS - FLANGER_2NDLFO_MIN_MS);
        fx->lfo2_freq = 1000.0f / period_ms;
        fx->lfo2_gain_target = SAFE_LFO_LIMIT;
        break;
    }
    case FX_PHASER: {
        /* Period 6–33 ms -> freq ~167–30 Hz. */
        float period_ms = PHASER_2NDLFO_MAX_MS - fx->param * (PHASER_2NDLFO_MAX_MS - PHASER_2NDLFO_MIN_MS);
        fx->lfo2_freq = 1000.0f / period_ms;
        fx->lfo2_gain_target = SAFE_LFO_LIMIT;
        break;
    }
    default:
        break;
    }
}

static void fx_reset_state(FxCore *fx) {
    fx->write_pos = 0;
    fx->lfo_phase = 0.0f;
    fx->lfo2_phase = 0.0f;
    fx->lfo2_freq = 0.0f;
    fx->lfo2_gain = 0.0f;
    fx->lfo2_gain_target = 0.0f;
    fx->f_x1_l = fx->f_x2_l = fx->f_y1_l = fx->f_y2_l = 0.0f;
    fx->f_x1_r = fx->f_x2_r = fx->f_y1_r = fx->f_y2_r = 0.0f;
    fx->ap_x1_l[0] = fx->ap_x1_l[1] = fx->ap_x1_l[2] = fx->ap_x1_l[3] = 0.0f;
    fx->ap_y1_l[0] = fx->ap_y1_l[1] = fx->ap_y1_l[2] = fx->ap_y1_l[3] = 0.0f;
    fx->ap_x1_r[0] = fx->ap_x1_r[1] = fx->ap_x1_r[2] = fx->ap_x1_r[3] = 0.0f;
    fx->ap_y1_r[0] = fx->ap_y1_r[1] = fx->ap_y1_r[2] = fx->ap_y1_r[3] = 0.0f;
    fx->hold_l = fx->hold_r = 0.0f;
    fx->hold_cnt = 0;
    fx->rand_seed = 123456789;
    /* B3: engage envelope starts at 1 (active) unless explicitly set */
    fx->env_gain = 1.0f;
    fx->env_target = 1.0f;
    fx->env_coef = smoothing_coef(4.351f / 1000.0f);  /* engage tau default */
}

int fx_core_init(FxCore *fx, FxType type, float fs, float *pool, int cap) {
    if (!fx || fs <= 0.0f)
        return -1;
    fx->type = type;
    fx->fs = fs;
    fx->color = 0.5f;
    fx->param = 0.0f;
    fx->bpm = 120.0f;
    fx->pool = pool;
    fx->cap = cap > 0 ? cap : 0;
    fx->active = 1;
    fx_reset_state(fx);
    fx_update_lfo2(fx);
    if (fx->pool && fx->cap >= 2)
        memset(fx->pool, 0, (size_t)fx->cap * sizeof(float));
    return 1;
}

void fx_core_retype(FxCore *fx, FxType type) {
    if (!fx)
        return;
    fx->type = type;
    fx->color = 0.5f;
    fx->param = 0.0f;
    /* B3: reset envelope to 0 for fade-in on engage */
    fx->env_gain = 0.0f;
    fx->env_target = 1.0f;
    fx->env_coef = smoothing_coef(4.351f / 1000.0f);  /* engage tau */
    fx_reset_state(fx);
    fx_update_lfo2(fx);
    if (fx->pool && fx->cap >= 2)
        memset(fx->pool, 0, (size_t)fx->cap * sizeof(float));
}

void fx_core_set_params(FxCore *fx, float color, float param, float bpm) {
    if (!fx)
        return;
    fx->color = color;
    fx->param = param;
    if (bpm > 20.0f && bpm < 300.0f)
        fx->bpm = bpm;
    fx_update_lfo2(fx);
}

/* B3: control thread sets engage/off envelope target.
 * tau_s: time constant in seconds (use 4.351e-3 for engage, 1.499 for off). */
void fx_core_set_envelope(FxCore *fx, float target, float tau_s) {
    if (!fx) return;
    fx->env_target = target;
    fx->env_coef = smoothing_coef(tau_s);
}

/* Audio thread: update envelope once per block (64 frames). */
static inline void fx_update_envelope(FxCore *fx) {
    fx->env_gain += fx->env_coef * (fx->env_target - fx->env_gain);
    if (fx->env_gain > 1.0f) fx->env_gain = 1.0f;
    if (fx->env_gain < 0.0f) fx->env_gain = 0.0f;
}

/* B1: update 2nd LFO phase and smoothed gain once per block. */
static inline void fx_update_lfo2_block(FxCore *fx) {
    if (fx->lfo2_freq <= 0.0f) return;
    float step = fx->lfo2_freq * (2.0f * (float)M_PI) / fx->fs * BLOCK_FRAMES;
    fx->lfo2_phase += step;
    if (fx->lfo2_phase > 2.0f * (float)M_PI)
        fx->lfo2_phase -= 2.0f * (float)M_PI;
    /* First-order smoothing on LFO gain (LFO_GAIN_SMOOTHING_TIME = 3.333 s). */
    float coef = smoothing_coef(LFO_GAIN_SMOOTHING_TIME);
    fx->lfo2_gain += coef * (fx->lfo2_gain_target - fx->lfo2_gain);
    if (fx->lfo2_gain > SAFE_LFO_LIMIT) fx->lfo2_gain = SAFE_LFO_LIMIT;
}

/* ---- delay-pool accessors (per-channel ring) ---- */
static inline float *dl_l(FxCore *fx) {
    return fx->pool ? &fx->pool[0] : NULL;
}
static inline float *dl_r(FxCore *fx) {
    return (fx->pool && fx->cap >= 2) ? &fx->pool[FX_POOL_LEN(fx)] : NULL;
}

static void process_echo(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    int len = FX_POOL_LEN(fx);
    if (len == 0) {
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        return;
    }
    float *bl = dl_l(fx), *br = dl_r(fx);
    float delay_sec = (60.0f / fx->bpm) * 0.75f;
    int delay = (int)(delay_sec * fx->fs);
    if (delay >= len)
        delay = len - 1;
    if (delay < 1)
        delay = 1;

    float feedback = 0.3f + fx->param * 0.4f;
    float wet = fx->color;
    int wp = fx->write_pos;

    /* B3: update envelope per block (n == 64) */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    for (int i = 0; i < n; i++) {
        int rl = (wp - delay + len) % len;
        float dl = bl[rl], dr = br[rl];
        bl[wp] = in[i].l + dl * feedback;
        br[wp] = in[i].r + dr * feedback;
        wp = (wp + 1) % len;

        out[i].l = in[i].l * (1.0f - wet * env) + dl * wet * env;
        out[i].r = in[i].r * (1.0f - wet * env) + dr * wet * env;
    }
    fx->write_pos = wp;
}

static void process_delay(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    int len = FX_POOL_LEN(fx);
    if (len == 0) {
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        return;
    }
    float *bl = dl_l(fx), *br = dl_r(fx);
    int delay = (int)((60.0f / fx->bpm) * 0.5f * fx->fs);
    if (delay >= len)
        delay = len - 1;
    if (delay < 1)
        delay = 1;

    float wet = fx->color;
    int wp = fx->write_pos;

    /* B3: update envelope per block */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    for (int i = 0; i < n; i++) {
        int rl = (wp - delay + len) % len;
        float dl = bl[rl], dr = br[rl];
        bl[wp] = in[i].l;
        br[wp] = in[i].r;
        wp = (wp + 1) % len;

        out[i].l = in[i].l * (1.0f - wet * env) + dl * wet * env;
        out[i].r = in[i].r * (1.0f - wet * env) + dr * wet * env;
    }
    fx->write_pos = wp;
}

static void process_reverb(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    int len = FX_POOL_LEN(fx);
    if (len == 0) {
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        return;
    }
    float *bl = dl_l(fx), *br = dl_r(fx);
    float wet = fx->color * 0.5f;
    /* Prime comb delays; scaled to fit the pool. */
    int d0 = 1116, d1 = 1356, d2 = 1422, d3 = 1617;
    if (d0 >= len) d0 = len - 1;
    if (d1 >= len) d1 = len - 1;
    if (d2 >= len) d2 = len - 1;
    if (d3 >= len) d3 = len - 1;

    int wp = fx->write_pos;

    /* B3: update envelope per block */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    for (int i = 0; i < n; i++) {
        float sl = bl[(wp - d0 + len) % len] + bl[(wp - d1 + len) % len] +
                   bl[(wp - d2 + len) % len] + bl[(wp - d3 + len) % len];
        float sr = br[(wp - d0 + len) % len] + br[(wp - d1 + len) % len] +
                   br[(wp - d2 + len) % len] + br[(wp - d3 + len) % len];
        sl *= 0.25f;
        sr *= 0.25f;

        bl[wp] = in[i].l + sl * 0.6f;
        br[wp] = in[i].r + sr * 0.6f;
        wp = (wp + 1) % len;

        out[i].l = in[i].l + sl * wet * env;
        out[i].r = in[i].r + sr * wet * env;
    }
    fx->write_pos = wp;
}

static void process_flanger(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    int len = FX_POOL_LEN(fx);
    if (len == 0) {
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        return;
    }
    float *bl = dl_l(fx), *br = dl_r(fx);
    float lfo_speed = 0.2f + fx->param * 2.0f;
    int depth = 33; /* ~0.75 ms sweep */
    if (depth >= len)
        depth = len - 1;
    float wet = fx->color;
    float phase_step = (2.0f * (float)M_PI * lfo_speed) / fx->fs;

    int wp = fx->write_pos;
    float ph = fx->lfo_phase;

    /* B3: update envelope per block */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    /* B1: update 2nd LFO per block (modulates depth) */
    fx_update_lfo2_block(fx);
    float lfo2_depth = fx->lfo2_gain * depth;  /* clamped by SAFE_LFO_LIMIT */

    for (int i = 0; i < n; i++) {
        ph += phase_step;
        if (ph > 2.0f * (float)M_PI)
            ph -= 2.0f * (float)M_PI;

        /* B1: 2nd LFO triangle modulates depth */
        float lfo2 = tri_lfo(fx->lfo2_phase);
        int off = (int)((sinf(ph) + 1.0f) * 0.5f * (depth + lfo2 * lfo2_depth));
        int rl = (wp - off + len) % len;

        bl[wp] = in[i].l;
        br[wp] = in[i].r;
        wp = (wp + 1) % len;

        out[i].l = in[i].l + bl[rl] * wet * env;
        out[i].r = in[i].r + br[rl] * wet * env;
    }
    fx->write_pos = wp;
    fx->lfo_phase = ph;
}

static void process_phaser(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    float lfo_speed = 0.5f;
    float wet = fx->color;
    float phase_step = (2.0f * (float)M_PI * lfo_speed) / fx->fs;

    float ph = fx->lfo_phase;

    /* B3: update envelope per block */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    /* B1: update 2nd LFO per block (modulates allpass coefficient) */
    fx_update_lfo2_block(fx);
    float lfo2_mod = fx->lfo2_gain;  /* clamped by SAFE_LFO_LIMIT */

    for (int i = 0; i < n; i++) {
        ph += phase_step;
        if (ph > 2.0f * (float)M_PI)
            ph -= 2.0f * (float)M_PI;
        /* B1: 2nd LFO triangle modulates allpass coefficient */
        float lfo2 = tri_lfo(fx->lfo2_phase);
        float a = 0.3f + 0.4f * (sinf(ph) + 1.0f) * 0.5f + lfo2 * lfo2_mod;

        float xl = in[i].l, xr = in[i].r;
        for (int s = 0; s < 4; s++) {
            float yl = -a * xl + fx->ap_x1_l[s] + a * fx->ap_y1_l[s];
            fx->ap_x1_l[s] = xl;
            fx->ap_y1_l[s] = yl;
            xl = yl;
            float yr = -a * xr + fx->ap_x1_r[s] + a * fx->ap_y1_r[s];
            fx->ap_x1_r[s] = xr;
            fx->ap_y1_r[s] = yr;
            xr = yr;
        }
        out[i].l = in[i].l * (1.0f - wet * 0.5f * env) + xl * wet * 0.5f * env;
        out[i].r = in[i].r * (1.0f - wet * 0.5f * env) + xr * wet * 0.5f * env;
    }
    fx->lfo_phase = ph;
}

static void process_filter(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    float c = fx->color; /* 0..1, 0.5 neutral */
    if (fabsf(c - 0.5f) < 0.02f) {
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        return;
    }
    float cutoff;
    if (c < 0.5f)
        cutoff = 20000.0f - (0.5f - c) * 2.0f * 19800.0f; /* LPF */
    else
        cutoff = 20.0f + (c - 0.5f) * 2.0f * 19980.0f;    /* HPF */

    /* B1: 2nd LFO modulates cutoff */
    fx_update_lfo2_block(fx);
    float lfo2 = tri_lfo(fx->lfo2_phase);
    cutoff *= (1.0f + lfo2 * fx->lfo2_gain);  /* SAFE_LFO_LIMIT clamp applied */

    float w0 = 2.0f * (float)M_PI * cutoff / fx->fs;
    float alpha = sinf(w0) / 1.414f;
    float cosw0 = cosf(w0);

    float b0, b1, b2, a0, a1, a2;
    if (c < 0.5f) {
        b0 = (1.0f - cosw0) / 2.0f;
        b1 = 1.0f - cosw0;
        b2 = (1.0f - cosw0) / 2.0f;
    } else {
        b0 = (1.0f + cosw0) / 2.0f;
        b1 = -(1.0f + cosw0);
        b2 = (1.0f + cosw0) / 2.0f;
    }
    a0 = 1.0f + alpha;
    a1 = -2.0f * cosw0;
    a2 = 1.0f - alpha;
    b0 /= a0;
    b1 /= a0;
    b2 /= a0;
    a1 /= a0;
    a2 /= a0;

    /* B3: update envelope per block */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    for (int i = 0; i < n; i++) {
        float yl = b0 * in[i].l + b1 * fx->f_x1_l + b2 * fx->f_x2_l -
                   a1 * fx->f_y1_l - a2 * fx->f_y2_l;
        fx->f_x2_l = fx->f_x1_l;
        fx->f_x1_l = in[i].l;
        fx->f_y2_l = fx->f_y1_l;
        fx->f_y1_l = yl;

        float yr = b0 * in[i].r + b1 * fx->f_x1_r + b2 * fx->f_x2_r -
                   a1 * fx->f_y1_r - a2 * fx->f_y2_r;
        fx->f_x2_r = fx->f_x1_r;
        fx->f_x1_r = in[i].r;
        fx->f_y2_r = fx->f_y1_r;
        fx->f_y1_r = yr;

        out[i].l = in[i].l * (1.0f - env) + yl * env;
        out[i].r = in[i].r * (1.0f - env) + yr * env;
    }
}

static void process_bitcrush(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    float norm = fx->color;
    int step = 1 + (int)(norm * 16.0f);
    float quant = 1.0f + (1.0f - norm) * 15.0f;

    /* B3: update envelope per block */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    for (int i = 0; i < n; i++) {
        if (fx->hold_cnt <= 0) {
            fx->hold_l = floorf(in[i].l * quant + 0.5f) / quant;
            fx->hold_r = floorf(in[i].r * quant + 0.5f) / quant;
            fx->hold_cnt = step;
        }
        fx->hold_cnt--;
        float yl = fx->hold_l;
        float yr = fx->hold_r;
        out[i].l = in[i].l * (1.0f - env) + yl * env;
        out[i].r = in[i].r * (1.0f - env) + yr * env;
    }
}

static void process_noise(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    float gain = fx->color * 0.4f;
    if (gain <= 0.001f) {
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        return;
    }
    uint32_t s = fx->rand_seed;

    /* B3: update envelope per block */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    for (int i = 0; i < n; i++) {
        s = s * 1103515245 + 12345;
        float nl = ((float)((s >> 16) & 0x7FFF) / 32768.0f - 0.5f) * gain * env;
        s = s * 1103515245 + 12345;
        float nr = ((float)((s >> 16) & 0x7FFF) / 32768.0f - 0.5f) * gain * env;
        out[i].l = in[i].l + nl;
        out[i].r = in[i].r + nr;
    }
    fx->rand_seed = s;
}

static void process_gcomp(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    float c = fx->color;
    if (c <= 0.01f) {
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        return;
    }
    float threshold = 0.9f - c * 0.7f;
    float ratio = 2.0f;

    /* B3: update envelope per block */
    fx_update_envelope(fx);
    float env = fx->env_gain;

    for (int i = 0; i < n; i++) {
        float il = in[i].l, ir = in[i].r;
        float al = il < 0.0f ? -il : il;
        float ar = ir < 0.0f ? -ir : ir;
        float ol = il, or = ir;
        if (al > threshold)
            ol = (il < 0.0f ? -1.0f : 1.0f) * (threshold + (al - threshold) / ratio);
        if (ar > threshold)
            or = (ir < 0.0f ? -1.0f : 1.0f) * (threshold + (ar - threshold) / ratio);
        out[i].l = in[i].l * (1.0f - env) + ol * env;
        out[i].r = in[i].r * (1.0f - env) + or * env;
    }
}

void fx_core_process(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    if (!fx || !in || !out || n <= 0)
        return;
    if (!fx->active) {
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        return;
    }

    switch (fx->type) {
    case FX_ECHO:
        process_echo(fx, in, out, n);
        break;
    case FX_DELAY:
        process_delay(fx, in, out, n);
        break;
    case FX_REVERB:
        process_reverb(fx, in, out, n);
        break;
    case FX_FLANGER:
        process_flanger(fx, in, out, n);
        break;
    case FX_PHASER:
        process_phaser(fx, in, out, n);
        break;
    case FX_FILTER:
        process_filter(fx, in, out, n);
        break;
    case FX_BITCRUSH:
        process_bitcrush(fx, in, out, n);
        break;
    case FX_NOISE:
        process_noise(fx, in, out, n);
        break;
    case FX_GCOMP:
        process_gcomp(fx, in, out, n);
        break;
    default:
        if (in != out)
            memcpy(out, in, (size_t)n * sizeof(Stereo));
        break;
    }
}
