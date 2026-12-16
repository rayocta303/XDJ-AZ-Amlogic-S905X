/* cfx_dsp.h -- Color FX DSP cores for RRFX (Crush, Sweep, Space, Noise+, Pitch+, Jet, Gate/Comp, Filter Echo; d25 bank 4: Tremolo, Zip, Classic Sweep, Vowel).
 *
 * Copyright (C) 2026 Johan Li and contributors.
 * License: GPL-3.0-or-later (see LICENSE).
 *
 * Plain C, header-only, no libm and no allocation: the injected library is
 * linked -nostdlib against the unit's libc/libpthread only, and the audio
 * thread must never allocate. Space gets its delay memory from the caller.
 *
 * Knob convention = stock firmware 1.08 (SoundColorFxFilter::changeColorValue
 * and calcParameter): the COLOR value v (0..1, stored by the engine at
 * object+16) is quantised to step = int(v*1023) >> 2 (0..255). Steps 126..129
 * are the neutral zone (NO_USE_COLOR_FILTER_STEP = 2 around 127.5), 126 steps
 * per side. In the neutral zone every effect here outputs its input exactly.
 *
 * Control rate: parameters are recomputed every CFX_CTRL frames from a
 * counter that persists across calls, so the output does not depend on how
 * the engine splits audio into blocks (tested).
 *
 * PARAMETER (d23): a second signed amount p (-1 .. 0 .. +1) from the AUX knob
 * (src/mods/param), chased like the knob. p = 0 multiplies by exactly 1.0, so the
 * sound at neutral is bit-identical to d22 (tested against d22's own output).
 *
 * Audio: interleaved stereo float frames {L,R}; in and out may be the same
 * buffer. Sample rate comes from the engine (44100 on firmware 1.08).
 */
#ifndef CFX_DSP_H
#define CFX_DSP_H

#include <stdint.h>
#include <string.h>

#define CFX_PI    3.14159265358979323846f
#define CFX_CTRL  16          /* frames per control-rate update                 */
#define CFX_KNOB_MS 5.0f      /* knob chase time constant                       */
#define CFX_ENGAGE 42.0f      /* blend reaches 1 after 3 knob steps from neutral */
#define CFX_IN_MAX 8.0f       /* effect paths clamp input to +-8 (+18 dBFS)      */

/* ------------------------------ helpers --------------------------------- */
static inline float cfx_den(float x)          /* NaN/Inf/denormal -> 0 */
{
    if (!(x < 1e30f && x > -1e30f)) return 0.0f;
    if (x < 1e-20f && x > -1e-20f) return 0.0f;
    return x;
}
static inline float cfx_clamp(float x, float lo, float hi)
{
    if (!(x >= lo)) return lo;                 /* also catches NaN */
    return x > hi ? hi : x;
}
static inline float cfx_absf(float x) { return x < 0.0f ? -x : x; }
static inline int cfx_floori(float x) { int i = (int)x; return (x < (float)i) ? i - 1 : i; }

/* 2^x, |rel err| < 2e-7 for x in [-126, 126]. */
static inline float cfx_exp2(float x)
{
    x = cfx_clamp(x, -126.0f, 126.0f);
    int i = cfx_floori(x + 0.5f);
    float f = (x - (float)i) * 0.69314718056f;           /* f in [-0.347, 0.347] */
    float p = 1.0f + f * (1.0f + f * (0.5f + f * (1.0f / 6 + f * (1.0f / 24 +
              f * (1.0f / 120 + f * (1.0f / 720 + f * (1.0f / 5040)))))));
    union { float f; uint32_t u; } v;
    v.u = (uint32_t)(i + 127) << 23;
    return v.f * p;
}
static inline float cfx_exp(float x) { return cfx_exp2(x * 1.44269504089f); }

/* log2(x), |abs err| < 1e-6 for x > 0; x <= 0 (or NaN) -> -126. */
static inline float cfx_log2(float x)
{
    if (!(x > 1.2e-38f)) return -126.0f;
    if (x > 1e38f) x = 1e38f;
    union { float f; uint32_t u; } v; v.f = x;
    int e = (int)(v.u >> 23) - 127;
    v.u = (v.u & 0x7fffffu) | 0x3f800000u;           /* mantissa m in [1, 2) */
    float m = v.f;
    if (m > 1.41421356f) { m *= 0.5f; e++; }          /* m in [0.707, 1.414] */
    float t = (m - 1.0f) / (m + 1.0f), t2 = t * t;  /* |t| < 0.172 */
    return (float)e + 2.88539008f * t * (1.0f + t2 * (1.0f / 3 + t2 * (1.0f / 5 + t2 * (1.0f / 7))));
}

/* sin and cos of w in [0, pi], abs err < 1e-6. */
static inline void cfx_sincos(float w, float *s, float *c)
{
    float sg = 1.0f;
    if (w > 0.5f * CFX_PI) { w = CFX_PI - w; sg = -1.0f; }
    float x2 = w * w;
    *s = w * (1.0f + x2 * (-1.0f / 6 + x2 * (1.0f / 120 + x2 * (-1.0f / 5040 +
         x2 * (1.0f / 362880 + x2 * (-1.0f / 39916800))))));
    *c = sg * (1.0f + x2 * (-0.5f + x2 * (1.0f / 24 + x2 * (-1.0f / 720 +
         x2 * (1.0f / 40320 + x2 * (-1.0f / 3628800 + x2 * (1.0f / 479001600)))))));
}

/* Stock knob value -> signed amount: -1 (full left) .. 0 (neutral) .. +1. */
static inline int cfx_knob_step(float v)
{
    v = cfx_clamp(v, 0.0f, 1.0f);
    return ((int)(v * 1023.0f)) >> 2;
}
static inline float cfx_knob_amount(float v)
{
    int step = cfx_knob_step(v);
    if (step < 126) return -(float)(126 - step) / 126.0f;
    if (step > 129) return (float)(step - 129) / 126.0f;
    return 0.0f;
}

/* Knob chaser at control rate; snaps exactly onto its target when close. */
typedef struct { float target, cur, k; } cfx_chase;
static inline void cfx_chase_init(cfx_chase *c, float fs, float v)
{
    c->target = c->cur = v;
    c->k = 1.0f - cfx_exp(-(float)CFX_CTRL / (CFX_KNOB_MS * 0.001f * fs));
}
static inline float cfx_chase_step(cfx_chase *c)
{
    float d = c->target - c->cur;
    c->cur = (d < 1e-4f && d > -1e-4f) ? c->target : c->cur + d * c->k;
    return c->cur;
}

/* Biquad (TDF-II), stereo state, RBJ low/high-pass. */
typedef struct { float b0, b1, b2, a1, a2, z1l, z2l, z1r, z2r; } cfx_bq;
static inline void cfx_bq_clear(cfx_bq *q) { q->z1l = q->z2l = q->z1r = q->z2r = 0.0f; }
static inline void cfx_bq_set(cfx_bq *q, int hp, float fc, float Q, float fs)
{
    fc = cfx_clamp(fc, 10.0f, fs * 0.49f);
    float s, c;
    cfx_sincos(2.0f * CFX_PI * fc / fs, &s, &c);
    float alpha = s / (2.0f * Q), ia0 = 1.0f / (1.0f + alpha);
    float k = hp ? (1.0f + c) : (1.0f - c);
    q->b0 = 0.5f * k * ia0;
    q->b1 = (hp ? -k : k) * ia0;
    q->b2 = q->b0;
    q->a1 = -2.0f * c * ia0;
    q->a2 = (1.0f - alpha) * ia0;
}
/* RBJ notch (type 0) and band-pass with 0 dB peak (type 1), d25 bank 4 */
static inline void cfx_bq_set_nb(cfx_bq *q, int bp, float fc, float Q, float fs)
{
    fc = cfx_clamp(fc, 10.0f, fs * 0.45f);
    float s, c;
    cfx_sincos(2.0f * CFX_PI * fc / fs, &s, &c);
    float alpha = s / (2.0f * Q), ia0 = 1.0f / (1.0f + alpha);
    if (bp) { q->b0 = alpha * ia0; q->b1 = 0.0f; q->b2 = -alpha * ia0; }
    else    { q->b0 = ia0; q->b1 = -2.0f * c * ia0; q->b2 = ia0; }
    q->a1 = -2.0f * c * ia0;
    q->a2 = (1.0f - alpha) * ia0;
}
static inline void cfx_bq_coefs(cfx_bq *d, const cfx_bq *s)
{
    d->b0 = s->b0; d->b1 = s->b1; d->b2 = s->b2; d->a1 = s->a1; d->a2 = s->a2;
}
static inline float cfx_bq_l(cfx_bq *q, float x)
{
    float y = q->b0 * x + q->z1l;
    q->z1l = cfx_den(q->b1 * x - q->a1 * y + q->z2l);
    q->z2l = cfx_den(q->b2 * x - q->a2 * y);
    return y;
}
static inline float cfx_bq_r(cfx_bq *q, float x)
{
    float y = q->b0 * x + q->z1r;
    q->z1r = cfx_den(q->b1 * x - q->a1 * y + q->z2r);
    q->z2r = cfx_den(q->b2 * x - q->a2 * y);
    return y;
}
static inline float cfx_smoothstep(float m) { return m * m * (3.0f - 2.0f * m); }

/* =============================== HIT GATE ================================
 * d25: the gate of Gate/Comp and of Sweep opens on hits, not
 * on level. Package 2 (d24) showed why: a level gate against the loudest peak of
 * the last 1.5 s lets only the loudest hits of a busy beat through, and a full mix
 * never drops low enough to close it.
 * Detector, on the mid (L+R)/2, in two bands split at 150 Hz (4th order each): kicks
 * stand out below over a bass line, snares, hats and claps above over a pad. In each
 * band a fast envelope (attack 0.1 ms, release 5 ms) is compared with the highest
 * fast level of the last 80 ms (twenty 4 ms windows; the window still running is not
 * counted; the newest 40 ms count fully, older windows less, down to 0.55 x at 80 ms,
 * so a hit of the same level a 16th later at 174 BPM still counts as new). A hit =
 * in either band, the fast level is a new high: above k x that, and
 * above a share of the recent (1.5 s) peak of either band, and above -60 dBFS. Anything
 * steady -- a bass line, a pad or chord whose partials beat against each other (beat
 * periods up to 80 ms) -- keeps making the same highs, so it never opens the gate,
 * and a hit counts the same in a quiet intro and a full drop.
 * It runs only while the knob is on the gate side (CPU); coming back, it starts clean with
 * the gate open for one hold (cfx_hit_wake), and needs about 80 ms to learn the level.
 * Gate: opens in 0.5 ms on a hit and holds for a length in beats from the deck BPM
 * (128 until given); a new hit restarts the hold; then closes in 2.5 ms (time
 * constant; -20 dB in about 6 ms). No level-following gain curve.
 * Sensitivity sens (-1 .. +1, the PARAMETER): -1 only the hardest hits (k = 2, 6 dB;
 * at least -6 dB of the recent peak), 0 k = 1.5 (3.5 dB; -12 dB), +1 every ghost
 * note (k = 1.4, 2.9 dB; -24 dB). Stereo-linked: one gain for both sides. */
#define CFX_HIT_NW 20                    /* reference windows: 20 x 4 ms = 80 ms */
typedef struct { float fast, wmax, ref, peak, w[CFX_HIT_NW]; } cfx_hitband;
typedef struct {
    float fs;
    cfx_bq h1, h2, l1, l2;               /* detector high- / low-pass (left state only) */
    cfx_hitband b[2];                    /* 0 below 150 Hz, 1 above */
    float fa, fr, peak_rel;
    float k, rel;                        /* new-high factor, share of the recent peak */
    int wi, wn, wk;                      /* window: position, length (4 ms), ring index */
    int hold, holdn;                     /* hold: frames left; holdn: hold length */
    float beats, bpm;                    /* hold in beats, deck BPM */
    float g, g_open, g_close;
    uint32_t hits;                       /* hits seen (bench) */
} cfx_hit;
#define CFX_HIT_HP     150.0f
#define CFX_HIT_FLOOR  0.001f            /* -60 dBFS */
static inline void cfx_hit_hold(cfx_hit *h)
{
    float bpm = (h->bpm >= 30.0f && h->bpm <= 300.0f) ? h->bpm : 128.0f;
    int n = (int)(h->beats * 60.0f / bpm * h->fs + 0.5f);
    h->holdn = n < 1 ? 1 : n;
}
/* hold in beats and the sensitivity (control rate) */
static inline void cfx_hit_set(cfx_hit *h, float beats, float sens)
{
    sens = cfx_clamp(sens, -1.0f, 1.0f);
    /* log2 k: 1 / 0.585 / 0.485 (k 2 / 1.5 / 1.4); log2 share: -6 / -12 / -24 dB */
    float lk = sens < 0.0f ? 0.58496f - 0.41504f * sens : 0.58496f - 0.10007f * sens;
    float lr = sens < 0.0f ? -1.9932f + 0.9966f * -sens : -1.9932f - 1.9932f * sens;
    h->k = cfx_exp2(lk);
    h->rel = cfx_exp2(lr);
    if (beats != h->beats) { h->beats = beats; cfx_hit_hold(h); }
}
static inline void cfx_hit_init(cfx_hit *h, float fs)
{
    memset(h, 0, sizeof *h);
    h->fs = fs;
    cfx_bq_set(&h->h1, 1, CFX_HIT_HP, 0.5412f, fs);          /* Butterworth 4th order: Q 0.541, 1.307 */
    cfx_bq_set(&h->h2, 1, CFX_HIT_HP, 1.3066f, fs);
    cfx_bq_set(&h->l1, 0, CFX_HIT_HP, 0.5412f, fs);
    cfx_bq_set(&h->l2, 0, CFX_HIT_HP, 1.3066f, fs);
    h->fa = 1.0f - cfx_exp(-1.0f / (0.0001f * fs));
    h->fr = cfx_exp(-1.0f / (0.005f * fs));
    h->peak_rel = cfx_exp(-1.0f / (1.5f * fs));
    h->g_open  = 1.0f - cfx_exp(-1.0f / (0.0005f * fs));
    h->g_close = 1.0f - cfx_exp(-1.0f / (0.0025f * fs));
    h->wn = (int)(0.004f * fs + 0.5f);
    if (h->wn < 1) h->wn = 1;
    h->beats = 0.125f; h->bpm = 128.0f;
    cfx_hit_hold(h);
    cfx_hit_set(h, 0.125f, 0.0f);
}
static inline void cfx_hit_bpm(cfx_hit *h, float bpm)
{
    if (!(bpm >= 30.0f && bpm <= 300.0f)) bpm = 128.0f;
    if (bpm != h->bpm) { h->bpm = bpm; cfx_hit_hold(h); }
}
/* The detector runs only while the gate side is in use (CPU). Coming back to it, it starts
 * from a clean state with the gate open for one hold, so engaging never mutes at once. */
static inline void cfx_hit_wake(cfx_hit *h)
{
    cfx_bq_clear(&h->h1); cfx_bq_clear(&h->h2); cfx_bq_clear(&h->l1); cfx_bq_clear(&h->l2);
    memset(h->b, 0, sizeof h->b);
    h->wi = 0; h->wk = 0;
    h->g = 1.0f; h->hold = h->holdn;
}
/* one band, one frame: 1 on a hit */
static inline int cfx_hitband_step(const cfx_hit *h, cfx_hitband *b, float a)
{
    b->fast = a > b->fast ? b->fast + (a - b->fast) * h->fa : cfx_den(b->fast * h->fr);
    if (b->fast > b->wmax) b->wmax = b->fast;
    b->peak = b->fast > b->peak ? b->fast : cfx_den(b->peak * h->peak_rel);
    float f = b->fast, pk = h->b[0].peak > h->b[1].peak ? h->b[0].peak : h->b[1].peak;
    return f > h->k * b->ref && f > h->rel * pk && f > CFX_HIT_FLOOR;
}
/* detector biquad, mono: no per-sample denormal checks (CPU); the input carries a 1e-15
 * offset so the states never fall into denormals, and NaN / Inf are cleared once on input */
static inline float cfx_hit_bq(cfx_bq *q, float x)
{
    float y = q->b0 * x + q->z1l;
    q->z1l = q->b1 * x - q->a1 * y + q->z2l;
    q->z2l = q->b2 * x - q->a2 * y;
    return y;
}
/* one frame: runs the detector, returns the gate gain (0 .. 1) */
static inline float cfx_hit_step(cfx_hit *h, float l, float r)
{
    float m = 0.5f * (cfx_clamp(l, -CFX_IN_MAX, CFX_IN_MAX) + cfx_clamp(r, -CFX_IN_MAX, CFX_IN_MAX));
    m = cfx_den(m) + 1e-15f;
    float w = cfx_absf(cfx_hit_bq(&h->l2, cfx_hit_bq(&h->l1, m)));
    float a = cfx_absf(cfx_hit_bq(&h->h2, cfx_hit_bq(&h->h1, m)));
    int hit = cfx_hitband_step(h, &h->b[0], w);
    hit |= cfx_hitband_step(h, &h->b[1], a);
    if (++h->wi >= h->wn) {                       /* a window is done: it joins the reference */
        h->wi = 0;
        for (int k = 0; k < 2; k++) {
            cfx_hitband *b = &h->b[k];
            b->w[h->wk] = b->wmax; b->wmax = 0.0f;
            float mx = 0.0f;                      /* newest 40 ms count fully, older ones less (0.55 at 80 ms) */
            for (int a = 0, j = h->wk; a < CFX_HIT_NW; a++, j = j ? j - 1 : CFX_HIT_NW - 1) {
                float v = b->w[j];                    /* j = the window a steps back (no division) */
                if (a >= CFX_HIT_NW / 2) v *= 1.0f - 0.045f * (float)(a - CFX_HIT_NW / 2 + 1);
                if (v > mx) mx = v;
            }
            b->ref = mx;
        }
        if (++h->wk >= CFX_HIT_NW) h->wk = 0;
    }
    if (hit) { if (h->hold <= 0) h->hits++; h->hold = h->holdn; }
    float t = 0.0f;
    if (h->hold > 0) { h->hold--; t = 1.0f; }
    h->g += (t - h->g) * (t > h->g ? h->g_open : h->g_close);
    h->g = cfx_den(h->g);
    return h->g;
}

/* ================================ CRUSH ==================================
 * Original design. Bit depth 16 -> 3 bits and sample-and-hold
 * decimation 1x -> 24x (amount^2, whole frames, so the first ~20% of travel
 * is bit reduction only), with a 12 kHz LPF blended in by amount.
 * The quantiser grid follows the signal's recent peak (alpha2 on hardware:
 * a fixed full-scale grid rounded normal-level music to silence at the ends).
 * Same on both sides of the knob.
 * PARAMETER (XDJ-XZ: "turn clockwise to increase the effect"): depth x 2^p, so
 * full left = half as deep, full right = twice as deep (capped at the maximum). */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr;
    float a, eng, q, invq, gain;
    int decim, hold;
    float hl, hr, peak, peak_rel;
    cfx_bq lp;
} cfx_crush;

static inline void cfx_crush_ctrl(cfx_crush *x)
{
    float s = cfx_chase_step(&x->knob);
    float d = cfx_clamp(cfx_absf(s) * cfx_exp2(cfx_chase_step(&x->par)), 0.0f, 1.0f);   /* depth */
    x->a = cfx_absf(s);
    x->eng = cfx_smoothstep(cfx_clamp(x->a * CFX_ENGAGE, 0.0f, 1.0f));
    if (x->a == 0.0f) d = 0.0f;
    x->a = d;                                    /* neutral COLOR stays exact bypass */
    float bits = 16.0f - 13.0f * x->a;
    x->q = cfx_exp2(bits - 1.0f);
    x->invq = 1.0f / x->q;
    x->decim = 1 + (int)(x->a * x->a * 23.0f);   /* whole frames: 1 near centre */
    x->gain = 1.0f;
}
static inline void cfx_crush_init(cfx_crush *x, float fs, float v)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_bq_set(&x->lp, 0, 12000.0f, 0.7071f, fs);
    x->peak_rel = cfx_exp(-1.0f / (0.5f * fs));     /* grid reference: 0.5 s peak */
    x->peak = 1e-3f;
    cfx_crush_ctrl(x);
}
static inline void cfx_crush_set(cfx_crush *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_crush_param(cfx_crush *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_crush_ctrl(x); } }

static inline float cfx_crush_q(const cfx_crush *x, float v, float ref, float iref)
{
    v = cfx_clamp(v, -CFX_IN_MAX, CFX_IN_MAX) * iref * x->q;   /* grid in units of the peak */
    return (float)cfx_floori(v + 0.5f) * x->invq * ref;
}
static inline void cfx_crush_process(cfx_crush *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_crush_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        float pk = cfx_absf(l) > cfx_absf(r) ? cfx_absf(l) : cfx_absf(r);
        pk = cfx_clamp(pk, 0.0f, CFX_IN_MAX);
        x->peak = pk > x->peak ? pk : x->peak * x->peak_rel;
        if (x->peak < 1e-3f) x->peak = 1e-3f;                      /* -60 dBFS floor */
        if (x->a == 0.0f) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        if (--x->hold <= 0) {
            float iref = 1.0f / x->peak;
            x->hold = x->decim;
            x->hl = cfx_crush_q(x, l, x->peak, iref);
            x->hr = cfx_crush_q(x, r, x->peak, iref);
        }
        float yl = x->hl, yr = x->hr;
        yl += x->a * (cfx_bq_l(&x->lp, yl) - yl);
        yr += x->a * (cfx_bq_r(&x->lp, yr) - yr);
        out[2 * i]     = cfx_den(l + x->eng * (yl * x->gain - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (yr * x->gain - r));
    }
}

/* ================================ SWEEP ==================================
 * Structural reconstruction of the XDJ-RX2 SoundColorFxSweep.
 * Right: HPF rising 20 Hz -> 1 kHz and LPF falling 20 kHz -> 4 kHz (4th order),
 * with up to +6 dB make-up, so full right is a usable mid band, not near-silence.
 * Left (d25): the hit gate (cfx_hit, above): it opens on each hit and holds for
 * 1/4 beat next to neutral down to 1/16 beat at full left (2^(-2 - 2a) beats at the
 * deck BPM), then closes in 2.5 ms. d24's gate opened on level (0.75 x the recent
 * peak): in package 2 it did little once bass and leads came in, and was choppy.
 * PARAMETER (DJM-900NXS2 / XDJ-XZ): right side, the band's centre moves by
 * 1.5 octaves x p (right = up); left side (d25), the gate's sensitivity as
 * Gate/Comp's: left only the hardest hits, right every ghost note. */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr;
    float s, eng, makeup, gl;
    cfx_bq hp1, hp2, lp1, lp2;
    cfx_hit hit;
    int cold;                            /* the hit detector is not running (knob not left) */
} cfx_sweep;

#define CFX_SWEEP_CENTRE   2000.0f
#define CFX_SWEEP_HP_MIN   20.0f
#define CFX_SWEEP_LP_MAX   20000.0f
#define CFX_SWEEP_PAR_OCT  1.5f      /* PARAMETER: band shift at full turn, octaves */

static inline void cfx_sweep_ctrl(cfx_sweep *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par);
    x->s = s;
    x->eng = cfx_smoothstep(cfx_clamp(cfx_absf(s) * CFX_ENGAGE, 0.0f, 1.0f));
    if (s > 0.0f) {
        /* 20 * 50^t and 20000 * 0.2^t; log2(50) = 5.643856, log2(0.2) = -2.321928 */
        float sh = cfx_exp2(CFX_SWEEP_PAR_OCT * p);   /* exactly 1.0 at p = 0 */
        float hp = CFX_SWEEP_HP_MIN * cfx_exp2(5.643856f * s) * sh;
        float lp = CFX_SWEEP_LP_MAX * cfx_exp2(-2.321928f * s) * sh;
        x->makeup = cfx_exp2(s);                       /* 0 .. +6 dB */
        cfx_bq_set(&x->hp1, 1, hp, 0.7071f, x->fs); cfx_bq_coefs(&x->hp2, &x->hp1);
        cfx_bq_set(&x->lp1, 0, lp, 0.7071f, x->fs); cfx_bq_coefs(&x->lp2, &x->lp1);
    }
    cfx_hit_set(&x->hit, cfx_exp2(-2.0f - 2.0f * (s < 0.0f ? -s : 0.0f)), p);
}
static inline void cfx_sweep_init(cfx_sweep *x, float fs, float v)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    cfx_hit_init(&x->hit, fs);
    x->cold = 1;
    x->makeup = 1.0f;
    cfx_bq_set(&x->hp1, 1, CFX_SWEEP_HP_MIN, 0.7071f, fs); x->hp2 = x->hp1;
    cfx_bq_set(&x->lp1, 0, CFX_SWEEP_LP_MAX, 0.7071f, fs); x->lp2 = x->lp1;
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_sweep_ctrl(x);
}
static inline void cfx_sweep_set(cfx_sweep *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_sweep_param(cfx_sweep *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_sweep_ctrl(x); } }
static inline void cfx_sweep_bpm(cfx_sweep *x, float bpm) { cfx_hit_bpm(&x->hit, bpm); }

static inline void cfx_sweep_process(cfx_sweep *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_sweep_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (x->s < 0.0f) {                              /* the detector runs on the gate side only */
            if (x->cold) { cfx_hit_wake(&x->hit); x->cold = 0; }
            x->gl = cfx_hit_step(&x->hit, l, r);
        } else x->cold = 1;
        if (x->s == 0.0f) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        float yl, yr;
        if (x->s > 0.0f) {
            float cl = cfx_clamp(l, -CFX_IN_MAX, CFX_IN_MAX), cr = cfx_clamp(r, -CFX_IN_MAX, CFX_IN_MAX);
            yl = x->makeup * cfx_bq_l(&x->lp2, cfx_bq_l(&x->lp1, cfx_bq_l(&x->hp2, cfx_bq_l(&x->hp1, cl))));
            yr = x->makeup * cfx_bq_r(&x->lp2, cfx_bq_r(&x->lp1, cfx_bq_r(&x->hp2, cfx_bq_r(&x->hp1, cr))));
        } else {
            yl = l * x->gl; yr = r * x->gl;
        }
        out[2 * i]     = cfx_den(l + x->eng * (yl - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (yr - r));
    }
}

/* ================================ SPACE ==================================
 * Original design: Freeverb, 8 damped combs + 4 allpasses per
 * channel, +23 samples stereo spread, delay set scaled from 44.1 kHz.
 * Wet = amount, room size 0.70 -> 0.84. Same on both sides of the knob.
 * Delay memory: cfx_space_floats(fs_max) floats, supplied by the caller.
 * d24 (cost): the tank runs per control chunk (CFX_CTRL frames), one delay
 * line at a time; a tiny constant offset on the tank input keeps it out of
 * denormals instead of a guard per sample. At exact neutral for 0.25 s the
 * tank stops and is cleared a little per chunk; leaving neutral starts from a
 * clean tank (never an old tail), finishing any clearing first.
 * PARAMETER (d24; DJM-900NXS2 manual: Space PARAMETER = feedback): the room size
 * (comb feedback) + 0.11 x p, so full left = a shorter tail, full right = a longer
 * one (at most 0.95). p = 0 leaves Space as before. */
#define CFX_SPACE_NC 8
#define CFX_SPACE_NA 4
static const int cfx_space_comb44[CFX_SPACE_NC] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
static const int cfx_space_ap44[CFX_SPACE_NA]   = {556, 441, 341, 225};
#define CFX_SPACE_SPREAD 23

typedef struct { float *buf; int len, idx; float filt; } cfx_comb;
typedef struct { float *buf; int len, idx; } cfx_ap;
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr, ok;
    float a, eng, fb, damp, wet;
    cfx_comb cl[CFX_SPACE_NC], cr[CFX_SPACE_NC];
    cfx_ap al[CFX_SPACE_NA], ar[CFX_SPACE_NA];
    float *mem;
    int memn, nz, grace, clr;   /* neutral frames, frames before idle, cleared floats */
} cfx_space;
#define CFX_SPACE_GRACE   0.25f     /* s at neutral before the tank stops */
#define CFX_SPACE_CLR     64        /* floats cleared per chunk while idle */
#define CFX_SPACE_ANTIDN  1e-18f    /* tank input offset against denormals */
#define CFX_SPACE_PAR     0.11f     /* PARAMETER: room size change at full turn */

static inline int cfx_space_len(int len44, float fs) { return (int)((float)len44 * fs / 44100.0f); }
static inline int cfx_space_floats(float fs)
{
    int t = 0;
    for (int i = 0; i < CFX_SPACE_NC; i++) t += 2 * cfx_space_len(cfx_space_comb44[i], fs) + CFX_SPACE_SPREAD;
    for (int i = 0; i < CFX_SPACE_NA; i++) t += 2 * cfx_space_len(cfx_space_ap44[i], fs) + CFX_SPACE_SPREAD;
    return t;
}
static inline void cfx_space_ctrl(cfx_space *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par);
    x->a = cfx_absf(s);
    x->eng = cfx_smoothstep(cfx_clamp(x->a * CFX_ENGAGE, 0.0f, 1.0f));
    x->fb = 0.70f + 0.14f * x->a;
    if (p != 0.0f) x->fb = cfx_clamp(x->fb + CFX_SPACE_PAR * p, 0.30f, 0.95f);
    x->damp = 0.25f;
    x->wet = x->a * 3.0f;
}
/* 'mem' (cap floats) need not be clean. If cap is too small for fs, Space stays bypassed. */
static inline void cfx_space_init(cfx_space *x, float fs, float v, float *mem, int cap)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_space_ctrl(x);
    if (!mem || cfx_space_floats(fs) > cap) return;
    x->mem = mem; x->memn = cfx_space_floats(fs);
    x->grace = (int)(CFX_SPACE_GRACE * fs);
    x->clr = 0; x->nz = x->grace;        /* starts idle; the tank is cleared before use (never here:
                                          * initialize() runs on the audio thread) */
    float *p = mem;
    for (int i = 0; i < CFX_SPACE_NC; i++) {
        int n = cfx_space_len(cfx_space_comb44[i], fs);
        x->cl[i].buf = p; x->cl[i].len = n; p += n;
        x->cr[i].buf = p; x->cr[i].len = n + CFX_SPACE_SPREAD; p += n + CFX_SPACE_SPREAD;
    }
    for (int i = 0; i < CFX_SPACE_NA; i++) {
        int n = cfx_space_len(cfx_space_ap44[i], fs);
        x->al[i].buf = p; x->al[i].len = n; p += n;
        x->ar[i].buf = p; x->ar[i].len = n + CFX_SPACE_SPREAD; p += n + CFX_SPACE_SPREAD;
    }
    x->ok = 1;
}
static inline void cfx_space_set(cfx_space *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_space_param(cfx_space *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_space_ctrl(x); } }

/* one comb over a chunk: acc[i] += output */
static inline void cfx_comb_blk(cfx_comb *c, const float *t, float *acc, int n, float fb, float damp)
{
    float f = c->filt, d1 = 1.0f - damp;
    int idx = c->idx, len = c->len, i = 0;
    while (i < n) {                          /* split where the line wraps */
        int e = len - idx < n - i ? len - idx : n - i;
        float *b = c->buf + idx;
        for (int j = 0; j < e; j++) {
            float y = b[j];
            f = y * d1 + f * damp;
            b[j] = t[i + j] + f * fb;
            acc[i + j] += y;
        }
        i += e; idx += e; if (idx >= len) idx = 0;
    }
    c->filt = f; c->idx = idx;
}
/* one allpass over a chunk, in place */
static inline void cfx_ap_blk(cfx_ap *a, float *x, int n)
{
    int idx = a->idx, len = a->len, i = 0;
    while (i < n) {
        int e = len - idx < n - i ? len - idx : n - i;
        float *b = a->buf + idx;
        for (int j = 0; j < e; j++) {
            float y = b[j], in = x[i + j];
            b[j] = in + y * 0.5f;
            x[i + j] = y - in;
        }
        i += e; idx += e; if (idx >= len) idx = 0;
    }
    a->idx = idx;
}
static inline void cfx_space_clean(cfx_space *x)
{
    for (int k = 0; k < CFX_SPACE_NC; k++) { x->cl[k].filt = x->cr[k].filt = 0.0f; }
}
static inline void cfx_space_process(cfx_space *x, const float *in, float *out, int n)
{
    float t[CFX_CTRL], sl[CFX_CTRL], sr[CFX_CTRL];
    int i = 0;
    while (i < n) {
        if (x->ctr == 0) cfx_space_ctrl(x);
        int m = CFX_CTRL - x->ctr;               /* frames to the next control update */
        if (m > n - i) m = n - i;
        x->ctr += m; if (x->ctr >= CFX_CTRL) x->ctr = 0;
        const float *ip = in + 2 * i; float *op = out + 2 * i;
        i += m;
        if (!x->ok) { if (op != ip) memcpy(op, ip, (size_t)m * 2 * sizeof *op); continue; }
        if (x->a == 0.0f) {
            if (x->nz < x->grace) x->nz += m;
            if (x->nz >= x->grace) {              /* idle: clear the tank a little at a time */
                if (x->clr < x->memn) {
                    int c = x->memn - x->clr < CFX_SPACE_CLR ? x->memn - x->clr : CFX_SPACE_CLR;
                    memset(x->mem + x->clr, 0, (size_t)c * sizeof *x->mem);
                    x->clr += c;
                }
                if (op != ip) memcpy(op, ip, (size_t)m * 2 * sizeof *op);
                continue;
            }
        } else {
            if (x->nz >= x->grace) {              /* leaving idle: finish clearing, start clean */
                if (x->clr < x->memn) memset(x->mem + x->clr, 0, (size_t)(x->memn - x->clr) * sizeof *x->mem);
                cfx_space_clean(x);
            }
            x->nz = 0; x->clr = 0;
        }
        /* the tank runs while engaged and during the grace time */
        for (int j = 0; j < m; j++) {
            t[j] = cfx_clamp((ip[2 * j] + ip[2 * j + 1]) * 0.5f, -CFX_IN_MAX, CFX_IN_MAX) * 0.015f + CFX_SPACE_ANTIDN;
            sl[j] = sr[j] = 0.0f;
        }
        for (int k = 0; k < CFX_SPACE_NC; k++) {
            cfx_comb_blk(&x->cl[k], t, sl, m, x->fb, x->damp);
            cfx_comb_blk(&x->cr[k], t, sr, m, x->fb, x->damp);
        }
        for (int k = 0; k < CFX_SPACE_NA; k++) { cfx_ap_blk(&x->al[k], sl, m); cfx_ap_blk(&x->ar[k], sr, m); }
        if (x->a == 0.0f) { if (op != ip) memcpy(op, ip, (size_t)m * 2 * sizeof *op); continue; }
        float g = x->eng * x->wet;
        for (int j = 0; j < m; j++) {
            op[2 * j]     = cfx_den(ip[2 * j] + g * sl[j]);
            op[2 * j + 1] = cfx_den(ip[2 * j + 1] + g * sr[j]);
        }
    }
}

/* ================================ NOISE+ =================================
 * d24, bank 2: the stock NOISE plus a PARAMETER for the noise volume
 * (DJM-750MK2 / DJM-2000NXS manuals). Built from the stock SoundColorFxNoise
 * (rbp 1.08 calcParameter / Whitenoise_Fil_Coef / execute, CODE): the dry
 * signal passes untouched and white noise is added through a band-pass with
 * 0.7 feedback from its own output. The knob's stock step f (0..255) sets the
 * band centre, 1.333 x 75 x 1.0406^f Hz on the left (f 0 = 100 Hz, rising toward
 * the centre) and the same curve from f = 128 on the right (rising to the right),
 * widening over the last 11 steps before each end of the curve, and the noise
 * level by stock's own per-step curve, faded in over the first quarter of each
 * side. Stock scales the noise by the channel TRIM (DigitalTrimCurve of the knob,
 * 0.3635 at TRIM centre); the caller passes that gain (cfx_noise_trim).
 * Our own: the noise generator (xorshift32 per channel), the knob read as
 * f = step exactly (cfx_knob_amount), and the PARAMETER: noise x 4^p
 * (-12 dB full left, +12 dB full right; p = 0 = stock level). */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr;
    float a, gain, trim;
    float b0, a1, a2;                    /* band-pass: b1 = 0, b2 = -b0 */
    float x1l, x2l, y1l, y2l, x1r, x2r, y1r, y2r;
    uint32_t rl, rr;
} cfx_noise;

#define CFX_NOISE_TRIM0 0.3635f           /* DigitalTrimCurve at TRIM centre */
#define CFX_NOISE_FB    0.7f              /* stock feedback around the band-pass */

/* stock level and fade for step f (float), CODE: SoundColorFxNoise::calcParameter */
static inline float cfx_noise_level(float f)
{
    float lv, s17, s13 = 1.0f;
    if (f > 127.0f) {
        if (f <= 132.0f) return 0.0f;
        s17 = (f - 132.0f) * (2.0f / 246.0f);
        if (f > 180.0f) { float t = 1.0f - (f - 180.0f) * 0.004f; t *= t; t *= t; s13 = t * t; }
        if (f < 157.0f) { float t = (157.0f - f) * 0.004f; lv = 0.8f - 80.0f * t * t; }
        else if (f < 182.0f) lv = 0.53661592f + 0.0105353632f * (182.0f - f);
        else lv = 0.011220184f * (f - 131.0f) * s13;
    } else {
        if (f > 123.0f) return 0.0f;
        s17 = 1.0f - f * (2.0f / 246.0f);
        if (f > 40.0f) { float t = 1.0f - (f - 40.0f) * 0.0014f; t *= t; t *= t; s13 = t * t; }
        lv = (124.0f - f) * 0.011220184f * s13;
    }
    float s16 = s17 < 0.25f ? 1.0f - 4.0f * s17 : 0.0f;
    return lv < 0.0f ? 0.0f : lv * (1.0f - s16 * s16);
}
/* stock band-pass for step f, CODE: Whitenoise_Fil_Coef (bilinear, no prewarp) */
static inline void cfx_noise_coef(cfx_noise *x, float f)
{
    float g = f > 127.0f ? f - 128.0f : f;
    float fc = 75.0f * cfx_exp2(0.0574499f * g);          /* 75 x 1.040625^g */
    float r0 = 1.0f;
    if (g > 116.0f) r0 = cfx_exp2(-(g - 116.0f) / 11.0f); /* 0.93893^(g-116) */
    float fr = fc * 2.0f * r0 / (2.0f * r0 - 0.5f);       /* 1.333 fc at r0 = 1 */
    float W = 2.0f * CFX_PI * fr / x->fs, A = W / r0, W2 = W * W;
    float iD = 1.0f / (W2 + A + 4.0f);
    x->b0 = A * iD;
    x->a1 = 2.0f * (W2 - 4.0f) * iD;
    x->a2 = (W2 - A + 4.0f) * iD;
}
static inline void cfx_noise_ctrl(cfx_noise *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par);
    x->a = s;
    if (s == 0.0f) { x->gain = 0.0f; return; }
    float f = s < 0.0f ? 126.0f + 126.0f * s : 129.0f + 126.0f * s;   /* = stock step */
    float eng = cfx_smoothstep(cfx_clamp(cfx_absf(s) * CFX_ENGAGE, 0.0f, 1.0f));
    x->gain = eng * cfx_noise_level(f) * x->trim * cfx_exp2(2.0f * p);
    cfx_noise_coef(x, f);
}
static inline void cfx_noise_init(cfx_noise *x, float fs, float v)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    x->trim = CFX_NOISE_TRIM0;
    x->rl = 0x67452301u; x->rr = 0xefcdab89u;
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_noise_ctrl(x);
}
static inline void cfx_noise_set(cfx_noise *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_noise_param(cfx_noise *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_noise_ctrl(x); } }
/* channel TRIM gain (0..1, DigitalTrimCurve); anything odd -> TRIM centre */
static inline void cfx_noise_trim(cfx_noise *x, float g) { x->trim = (g >= 0.0f && g <= 1.0f) ? g : CFX_NOISE_TRIM0; }

static inline float cfx_noise_rnd(uint32_t *s)            /* uniform -1 .. 1 */
{
    uint32_t v = *s; v ^= v << 13; v ^= v >> 17; v ^= v << 5; *s = v;
    return (float)(int32_t)v * (1.0f / 2147483648.0f);
}
static inline void cfx_noise_process(cfx_noise *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_noise_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (x->a == 0.0f) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        float nl = cfx_noise_rnd(&x->rl) + CFX_NOISE_FB * x->y1l;
        float nr = cfx_noise_rnd(&x->rr) + CFX_NOISE_FB * x->y1r;
        float yl = x->b0 * (nl - x->x2l) - x->a1 * x->y1l - x->a2 * x->y2l;
        float yr = x->b0 * (nr - x->x2r) - x->a1 * x->y1r - x->a2 * x->y2r;
        x->x2l = x->x1l; x->x1l = nl; x->y2l = x->y1l; x->y1l = cfx_den(yl);
        x->x2r = x->x1r; x->x1r = nr; x->y2r = x->y1r; x->y1r = cfx_den(yr);
        out[2 * i]     = cfx_den(l + x->gain * x->y1l);
        out[2 * i + 1] = cfx_den(r + x->gain * x->y1r);
    }
}

/* ================================ PITCH+ =================================
 * d24, bank 2: our own pitch shifter with a PARAMETER for the range
 * (DDJ-1000SRT: PARAMETER picks the pitch range; exact span *unconfirmed*).
 * Stock RR PITCH (SoundColorFxPitch::calcParameter, CODE) spans ratio 0.5 at
 * full left to 2.0 at full right, linear in ratio: one octave either way. Pitch+
 * spans +-12 semitones at PARAMETER centre (= stock's ends), linear in semitones,
 * narrowing to +-1 semitone at PARAMETER full left and widening to +-24 at full
 * right (our choice, *unconfirmed* by any manual).
 * Method (splice shifter): one tap reads the delay line at 'ratio' frames per
 * frame, so its delay drifts by (1 - ratio) a frame. Before the delay leaves its
 * range (6 .. 34 ms), the tap cross-fades over 5.8 ms (shorter above ratio 2, so
 * the delay drifts at most 256 frames meanwhile) to a new delay 10 .. 22 ms
 * away, picked where the sound lines up best with what the tap is reading
 * (normalised correlation of the mono signal: every 4th lag on 32 points, then
 * +-3 lags on 128 points), so the splice
 * is in phase. Stock PITCH also splices at chosen points (zeroDetect, judgeMove;
 * delay 88 .. 882 frames, 128-frame cross-fade). Latency 6 .. 34 ms. Delay
 * memory comes from the caller (cfx_pitch_floats(fs)); too little = exact
 * bypass. COLOR blends the shifted sound in over the first 3 knob steps
 * (CFX_ENGAGE), then it is all wet. */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr, ok;
    float a, eng, rate;                  /* rate = 1 - ratio: delay change per frame */
    float d, d2;                         /* delay of the tap (frames); of the incoming tap */
    int xf, xn;                          /* cross-fade frames left (0 = none), its length */
    int X, L, J0, JS, dlo, dhi;          /* cross-fade, correlation length, jump range, delay range */
    float ixn;
    float *buf; int len, mask, w;        /* stereo delay line, len = power of 2 */
} cfx_pitch;

/* frames at 44.1 kHz (scaled with the rate) */
#define CFX_PITCH_X   256                 /* cross-fade 5.8 ms */
#define CFX_PITCH_L   256                 /* correlation length */
#define CFX_PITCH_J0  441                 /* jump at least 10 ms ... */
#define CFX_PITCH_JS  528                 /* ... and up to 22 ms (search 12 ms: down to 83 Hz) */

static inline int cfx_pitch_sc(int n44, float fs) { int v = (int)((float)n44 * fs / 44100.0f); return v < 8 ? 8 : v & ~3; }
static inline int cfx_pitch_dhi(float fs)
{
    return cfx_pitch_sc(CFX_PITCH_L, fs) + cfx_pitch_sc(CFX_PITCH_J0, fs) + cfx_pitch_sc(CFX_PITCH_JS, fs) + cfx_pitch_sc(CFX_PITCH_X, fs);
}
static inline int cfx_pitch_frames(float fs)
{
    int need = cfx_pitch_dhi(fs) + cfx_pitch_sc(CFX_PITCH_X, fs) + 8, len = 64;
    while (len < need) len <<= 1;
    return len;
}
static inline int cfx_pitch_floats(float fs) { return 2 * cfx_pitch_frames(fs); }
/* semitones at full COLOR for PARAMETER p: 1 (p -1) .. 12 (p 0) .. 24 (p +1) */
static inline float cfx_pitch_span(float p)
{
    return 12.0f * cfx_exp2(p < 0.0f ? 3.5849625f * p : p);
}
static inline void cfx_pitch_ctrl(cfx_pitch *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par);
    x->a = s;
    x->eng = cfx_smoothstep(cfx_clamp(cfx_absf(s) * CFX_ENGAGE, 0.0f, 1.0f));
    x->rate = 1.0f - cfx_exp2(s * cfx_pitch_span(p) * (1.0f / 12.0f));
}
static inline void cfx_pitch_init(cfx_pitch *x, float fs, float v, float *mem, int cap)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    x->X = cfx_pitch_sc(CFX_PITCH_X, fs);
    x->L = cfx_pitch_sc(CFX_PITCH_L, fs);
    x->J0 = cfx_pitch_sc(CFX_PITCH_J0, fs); x->JS = cfx_pitch_sc(CFX_PITCH_JS, fs);
    x->dlo = x->L; x->dhi = cfx_pitch_dhi(fs);
    x->d = 0.5f * (float)(x->dlo + x->dhi);
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_pitch_ctrl(x);
    if (!mem || cfx_pitch_floats(fs) > cap) return;
    x->len = cfx_pitch_frames(fs); x->mask = x->len - 1;
    memset(mem, 0, (size_t)2 * x->len * sizeof *mem);
    x->buf = mem;
    x->ok = 1;
}
static inline void cfx_pitch_set(cfx_pitch *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_pitch_param(cfx_pitch *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_pitch_ctrl(x); } }

/* one tap: delay d frames (>= 1) behind the newest frame, linear interpolation */
static inline void cfx_pitch_tap(const cfx_pitch *x, float d, float *l, float *r)
{
    int di = (int)d; float fr = d - (float)di;
    int i0 = (x->w - di) & x->mask, i1 = (i0 - 1) & x->mask;
    const float *p0 = x->buf + 2 * i0, *p1 = x->buf + 2 * i1;
    *l = p0[0] + fr * (p1[0] - p0[0]);
    *r = p0[1] + fr * (p1[1] - p0[1]);
}
static inline float cfx_pitch_m(const cfx_pitch *x, int pos) { const float *q = x->buf + 2 * (pos & x->mask); return q[0] + q[1]; }
/* Lag J0 .. J0+JS (dir +1: further back, dir -1: nearer) where the L frames from
 * the tap's read position match best (normalised correlation; coarse, then +-3). */
static inline int cfx_pitch_search(const cfx_pitch *x, int dir)
{
    int p = x->w - (int)x->d, best = x->J0, lo, hi;
    float bs = -1e30f;
    for (int pass = 0; pass < 2; pass++) {
        int st = pass ? 1 : 4, is = pass ? 2 : 8;   /* coarse: every 4th lag, 32 points */
        if (pass) { lo = best - 3; hi = best + 3; if (lo < x->J0) lo = x->J0; if (hi > x->J0 + x->JS) hi = x->J0 + x->JS; }
        else { lo = x->J0; hi = x->J0 + x->JS; }
        for (int j = lo; j <= hi; j += st) {
            int q = p - dir * j;
            float c = 0.0f, e = 1e-9f;
            for (int i = 0; i < x->L; i += is) {
                float u = cfx_pitch_m(x, q + i);
                c += cfx_pitch_m(x, p + i) * u; e += u * u;
            }
            float sc = c * cfx_absf(c) / e;            /* sign-kept c^2 / energy */
            if (sc > bs) { bs = sc; best = j; }
        }
    }
    return best;
}
static inline void cfx_pitch_process(cfx_pitch *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_pitch_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (!x->ok) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        float *wp = x->buf + 2 * x->w;            /* the line always runs: ready when engaged */
        wp[0] = cfx_clamp(cfx_den(l), -CFX_IN_MAX, CFX_IN_MAX);
        wp[1] = cfx_clamp(cfx_den(r), -CFX_IN_MAX, CFX_IN_MAX);
        float yl = l, yr = r;
        if (x->a != 0.0f) {
            float rt = x->rate, ar = cfx_absf(rt);
            /* cross-fade X frames, shorter above ratio 2 so the delay drifts at most X
             * frames during it (less than the shortest jump) */
            int xn = ar > 1.0f ? (int)((float)x->X / ar) : x->X;
            float ext = (float)xn * rt;                      /* drift over one cross-fade */
            if (!x->xf) {                                    /* splice before leaving the range */
                int j = 0;
                if (rt < 0.0f && x->d + ext <= (float)x->dlo) j = cfx_pitch_search(x, 1);
                else if (rt > 0.0f && x->d + ext >= (float)x->dhi) j = -cfx_pitch_search(x, -1);
                if (j) { x->d2 = x->d + (float)j; x->xf = x->xn = xn; x->ixn = 1.0f / (float)xn; }
            }
            float wl, wr;
            cfx_pitch_tap(x, x->d, &wl, &wr);
            if (x->xf) {
                float g = cfx_smoothstep(1.0f - (float)x->xf * x->ixn), l2, r2;
                cfx_pitch_tap(x, x->d2, &l2, &r2);
                wl += g * (l2 - wl); wr += g * (r2 - wr);
                x->d2 = cfx_clamp(x->d2 + rt, 1.0f, (float)(x->len - 2));
            }
            x->d = cfx_clamp(x->d + rt, 1.0f, (float)(x->len - 2));
            if (x->xf && --x->xf == 0) x->d = x->d2;
            yl = cfx_den(l + x->eng * (wl - l));
            yr = cfx_den(r + x->eng * (wr - r));
        }
        x->w = (x->w + 1) & x->mask;
        out[2 * i] = yl; out[2 * i + 1] = yr;
    }
}

/* ================================== JET ==================================
 * d24, bank 3: flanger set by the knob, as Pioneer's Jet Color FX
 * (DDJ-SZ2 / DDJ-RZX manuals: COLOR changes the jet effect; the curve here is
 * ours). One delay line per channel with feedback; the output is dry + delayed,
 * so the comb notches move as the knob turns. The delay is 1 ms next to neutral
 * on both sides, rising to 11.3 ms at full left (notches move down, "low") and
 * falling to 0.25 ms at full right (notches move up, "high"); it glides with a
 * 10 ms time constant per frame, so turning makes the jet sweep with no steps.
 * PARAMETER = resonance (feedback): 0.55 + 0.35 x p (0.20 .. 0.90; Pioneer's
 * wording for Jet's PARAMETER *unconfirmed*). The output gain follows the feedback
 * so the comb peaks and the average level sit about equally far from 0 dB
 * (about +-1.5 dB at 0.20, +-6 dB at 0.90). Delay memory from the caller
 * (cfx_jet_floats(fs)); too little = exact bypass. */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr, ok;
    float a, eng, dt, d, dk, fb, g;      /* target / current delay (frames), glide, feedback, gain */
    float *buf; int len, mask, w;        /* stereo line, len = power of 2 */
} cfx_jet;

#define CFX_JET_MS0   1.0f                /* delay next to neutral, ms */
#define CFX_JET_OCTL  3.5f                /* full left: x 2^3.5 = 11.3 ms */
#define CFX_JET_OCTR  2.0f                /* full right: / 4 = 0.25 ms */
#define CFX_JET_FB0   0.55f
#define CFX_JET_FBP   0.35f

static inline int cfx_jet_frames(float fs)
{
    int need = (int)(CFX_JET_MS0 * 0.001f * fs * cfx_exp2(CFX_JET_OCTL)) + 8, len = 64;
    while (len < need) len <<= 1;
    return len;
}
static inline int cfx_jet_floats(float fs) { return 2 * cfx_jet_frames(fs); }
static inline void cfx_jet_ctrl(cfx_jet *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par);
    x->a = s;
    x->eng = cfx_smoothstep(cfx_clamp(cfx_absf(s) * CFX_ENGAGE, 0.0f, 1.0f));
    float oct = s < 0.0f ? -CFX_JET_OCTL * s : -CFX_JET_OCTR * s;
    x->dt = cfx_clamp(CFX_JET_MS0 * 0.001f * x->fs * cfx_exp2(oct), 2.0f, (float)(x->len ? x->len - 3 : 2));
    float fb = cfx_clamp(CFX_JET_FB0 + CFX_JET_FBP * p, 0.0f, 0.9f);
    x->fb = fb;
    /* g^2 x peak x rms = 1: peak = (2 - fb) / (1 - fb), rms^2 = 1 + 1 / (1 - fb^2) */
    float pk = (2.0f - fb) / (1.0f - fb), rm2 = 1.0f + 1.0f / (1.0f - fb * fb);
    x->g = cfx_exp2(-0.5f * cfx_log2(pk) - 0.25f * cfx_log2(rm2));
}
static inline void cfx_jet_init(cfx_jet *x, float fs, float v, float *mem, int cap)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    x->dk = 1.0f - cfx_exp(-1.0f / (0.010f * fs));
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    if (mem && cfx_jet_floats(fs) <= cap) {
        x->len = cfx_jet_frames(fs); x->mask = x->len - 1;
        memset(mem, 0, (size_t)2 * x->len * sizeof *mem);
        x->buf = mem; x->ok = 1;
    }
    cfx_jet_ctrl(x);
    x->d = x->dt;
}
static inline void cfx_jet_set(cfx_jet *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_jet_param(cfx_jet *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_jet_ctrl(x); } }

static inline void cfx_jet_process(cfx_jet *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_jet_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (!x->ok) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        x->d += (x->dt - x->d) * x->dk;
        int di = (int)x->d; float fr = x->d - (float)di;
        const float *p0 = x->buf + 2 * ((x->w - di) & x->mask), *p1 = x->buf + 2 * ((x->w - di - 1) & x->mask);
        float tl = p0[0] + fr * (p1[0] - p0[0]), tr = p0[1] + fr * (p1[1] - p0[1]);
        float cl = cfx_clamp(l, -CFX_IN_MAX, CFX_IN_MAX), cr = cfx_clamp(r, -CFX_IN_MAX, CFX_IN_MAX);
        float *wp = x->buf + 2 * x->w;
        if (x->a == 0.0f) {                       /* neutral: line runs without feedback, exact output */
            wp[0] = cl; wp[1] = cr;
            x->w = (x->w + 1) & x->mask;
            out[2 * i] = l; out[2 * i + 1] = r;
            continue;
        }
        wp[0] = cfx_den(cl + x->fb * tl);
        wp[1] = cfx_den(cr + x->fb * tr);
        x->w = (x->w + 1) & x->mask;
        out[2 * i]     = cfx_den(l + x->eng * (x->g * (cl + tl) - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (x->g * (cr + tr) - r));
    }
}

/* =============================== GATE/COMP ===============================
 * d24, bank 2. COLOR as the DJM-900NXS (2012) GATE/COMP: left = a gate
 * that makes the sound tight (cuts the quieter parts between hits), right = a
 * compressor that makes it denser and louder.
 * Left (d25): the hit gate (cfx_hit): opens on each hit, holds 1/8 beat next to
 * neutral down to 1/32 beat at full left (2^(-3 - 2a) beats at the deck BPM; 174 BPM:
 * 43 -> 11 ms), closes in 2.5 ms. PARAMETER = sensitivity: left only the hardest
 * hits, right every ghost note. d24's level gate (0.9 x the recent peak) was
 * "choppy" and "stopped working when the beat is busy" in package 2.
 * Right (compressor, ours): stereo-linked peak detector, release 120 ms. Threshold
 * 6 dB below the recent peak at the first step, down to 18 dB below at full; ratio
 * 1:1 -> 6:1 with the knob; the reduction at the peak level capped at 15 dB, make-up
 * 93 % of it, so loud parts stay within 1 dB and quieter parts come up.
 * PARAMETER (d25) = attack: 1 ms at centre (as d24), 30 ms full left (hits pass before the
 * gain comes down: punchier), 0.1 ms full right (flatter); the gain glides over
 * 2 ms, or over the attack time when that is shorter. d24's PARAMETER moved the
 * threshold and did little at full COLOR. */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr;
    float s, eng, slope, tdb, mk;        /* comp: 1-1/ratio, threshold (log2 below peak), make-up (log2) */
    float peak, gl, cenv, cg;
    float peak_rel, c_att, c_rel, c_gk, att_ms;
    cfx_hit hit;
    int cold;                            /* the hit detector is not running (knob not left) */
} cfx_gcomp;

#define CFX_GCOMP_DB0   6.0f              /* comp threshold below the peak, first step */
#define CFX_GCOMP_DB1   12.0f             /* ... plus this at full */
#define CFX_GCOMP_MK    0.93f             /* make-up = this x the reduction at the peak (d24: 0.8) */
#define CFX_GCOMP_RPK   15.0f             /* dB: most reduction at the peak level (d24: make-up cap 15) */
#define CFX_GCOMP_RMAX  5.0f              /* ratio 1 + this at full */
#define CFX_DB2L        0.16609640f       /* log2 per dB */

static inline void cfx_gcomp_ctrl(cfx_gcomp *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par), a = cfx_absf(s);
    x->s = s;
    x->eng = cfx_smoothstep(cfx_clamp(a * CFX_ENGAGE, 0.0f, 1.0f));
    cfx_hit_set(&x->hit, cfx_exp2(-3.0f - 2.0f * (s < 0.0f ? a : 0.0f)), p);
    if (s > 0.0f) {
        float tdb = CFX_GCOMP_DB0 + CFX_GCOMP_DB1 * a;
        x->slope = 1.0f - 1.0f / (1.0f + CFX_GCOMP_RMAX * a);
        if (x->slope > 0.0f && tdb * x->slope > CFX_GCOMP_RPK) tdb = CFX_GCOMP_RPK / x->slope;
        x->tdb = tdb * CFX_DB2L;
        x->mk = CFX_GCOMP_MK * x->tdb * x->slope;
        /* attack: 1 ms at p = 0 (as d24), 2^(-p log2 30) = 30 ms at p = -1, 2^(-p log2 10) = 0.1 ms at p = +1 */
        float ms = cfx_exp2(p < 0.0f ? -4.906891f * p : -3.321928f * p);
        if (ms != x->att_ms) {
            float gl = ms < 2.0f ? ms : 2.0f;            /* gain glide: 2 ms, shorter with a fast attack */
            x->att_ms = ms;
            x->c_att = 1.0f - cfx_exp(-1.0f / (0.001f * ms * x->fs));
            x->c_gk  = 1.0f - cfx_exp(-1.0f / (0.001f * gl * x->fs));
        }
    }
}
static inline void cfx_gcomp_bpm(cfx_gcomp *x, float bpm) { cfx_hit_bpm(&x->hit, bpm); }
static inline void cfx_gcomp_init(cfx_gcomp *x, float fs, float v)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    cfx_hit_init(&x->hit, fs);
    x->cold = 1;
    x->peak_rel = cfx_exp(-1.0f / (1.5f * fs));
    x->att_ms   = 1.0f;
    x->c_att    = 1.0f - cfx_exp(-1.0f / (0.001f * fs));
    x->c_rel    = cfx_exp(-1.0f / (0.120f * fs));
    x->c_gk     = 1.0f - cfx_exp(-1.0f / (0.002f * fs));    /* gain glide 2 ms */
    x->cg = 1.0f;
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_gcomp_ctrl(x);
}
static inline void cfx_gcomp_set(cfx_gcomp *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_gcomp_param(cfx_gcomp *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_gcomp_ctrl(x); } }

static inline void cfx_gcomp_process(cfx_gcomp *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_gcomp_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        float al = cfx_clamp(cfx_absf(l), 0.0f, CFX_IN_MAX), ar = cfx_clamp(cfx_absf(r), 0.0f, CFX_IN_MAX);
        if (x->s < 0.0f) {                              /* the hit detector runs on the gate side only */
            if (x->cold) { cfx_hit_wake(&x->hit); x->cold = 0; }
            x->gl = cfx_hit_step(&x->hit, l, r);
        } else x->cold = 1;
        float pk = al > ar ? al : ar;
        x->peak = pk > x->peak ? pk : cfx_den(x->peak * x->peak_rel);
        x->cenv = pk > x->cenv ? x->cenv + (pk - x->cenv) * x->c_att : cfx_den(x->cenv * x->c_rel);
        if (x->s == 0.0f) { x->cg = 1.0f; out[2 * i] = l; out[2 * i + 1] = r; continue; }
        float yl, yr;
        if (x->s < 0.0f) {
            yl = l * x->gl; yr = r * x->gl;
        } else {
            /* level above the threshold, in log2 units */
            float over = cfx_log2(x->cenv) - cfx_log2(x->peak > 1e-4f ? x->peak : 1e-4f) + x->tdb;
            float t = cfx_exp2(x->mk - (over > 0.0f ? over * x->slope : 0.0f));
            x->cg += (t - x->cg) * x->c_gk;
            yl = cfx_clamp(l, -CFX_IN_MAX, CFX_IN_MAX) * x->cg;
            yr = cfx_clamp(r, -CFX_IN_MAX, CFX_IN_MAX) * x->cg;
        }
        out[2 * i]     = cfx_den(l + x->eng * (yl - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (yr - r));
    }
}

/* ============================== FILTER ECHO ==============================
 * d24, bank 2. COLOR as rekordbox's Filter Echo idea: left = low-pass +
 * echo (cutoff falls 20 kHz -> 200 Hz), right = high-pass + echo (cutoff rises
 * 20 Hz -> 4 kHz), 2nd order, Q 1.0. The echo takes the filtered sound, and its
 * feedback loop runs through the same filter (Q 0.71), so each repeat comes back
 * more filtered. Echo level 0 at the knob's first step, full (0.7) from a third of
 * the way. Delay = half a beat at the deck's BPM (cfx_fecho_bpm, 60 .. 200; 128 until
 * given), at most 0.5 s; it glides (50 ms) when the BPM changes.
 * PARAMETER = feedback: 0.50 at centre, 0.20 full left, 0.85 full right (Pioneer's
 * wording for this effect *unconfirmed*; DUB ECHO's PARAMETER is feedback).
 * At neutral the output is exact; the line keeps the tail for 0.25 s (back in that
 * time = the tail goes on), then idles and is cleared a little per control step;
 * leaving idle starts from a clean line. Memory from the caller (cfx_fecho_floats). */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr, ok;
    float a, s, eng, mix, fb, dt, d, dk, bpm;
    cfx_bq f, lp;                        /* main filter, loop filter */
    int side;                            /* -1 LPF, +1 HPF, 0 none yet */
    float *buf; int len, mask, w;
    int nz, grace, clr, memn;
} cfx_fecho;

#define CFX_FECHO_MAXS  0.5f              /* s: half a beat at 60 BPM */
#define CFX_FECHO_MIX   0.7f
#define CFX_FECHO_FB0   0.50f
#define CFX_FECHO_LIM   3.0f              /* echo line clamp (+9.5 dBFS): a spike is never replayed louder */

static inline int cfx_fecho_frames(float fs)
{
    int need = (int)(CFX_FECHO_MAXS * fs) + 8, len = 64;
    while (len < need) len <<= 1;
    return len;
}
static inline int cfx_fecho_floats(float fs) { return 2 * cfx_fecho_frames(fs); }
static inline void cfx_fecho_ctrl(cfx_fecho *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par), a = cfx_absf(s);
    x->s = s; x->a = a;
    x->eng = cfx_smoothstep(cfx_clamp(a * CFX_ENGAGE, 0.0f, 1.0f));
    x->mix = CFX_FECHO_MIX * cfx_smoothstep(cfx_clamp(a * 3.0f, 0.0f, 1.0f));
    x->fb = cfx_clamp(CFX_FECHO_FB0 + (p > 0.0f ? 0.35f : 0.30f) * p, 0.0f, 0.9f);
    x->dt = cfx_clamp(30.0f * x->fs / x->bpm, 2.0f, (float)(x->len ? x->len - 3 : 2));
    if (s != 0.0f) {
        int hp = s > 0.0f;
        float fc = hp ? 20.0f * cfx_exp2(7.643856f * a) : 20000.0f * cfx_exp2(-6.643856f * a);
        cfx_bq_set(&x->f, hp, fc, 1.0f, x->fs);
        cfx_bq_set(&x->lp, hp, fc, 0.7071f, x->fs);
        if (x->side != (hp ? 1 : -1)) { cfx_bq_clear(&x->f); cfx_bq_clear(&x->lp); x->side = hp ? 1 : -1; }
    }
}
static inline void cfx_fecho_init(cfx_fecho *x, float fs, float v, float *mem, int cap)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    x->bpm = 128.0f;
    x->dk = 1.0f - cfx_exp(-1.0f / (0.050f * fs));
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    if (mem && cfx_fecho_floats(fs) <= cap) {
        x->len = cfx_fecho_frames(fs); x->mask = x->len - 1;
        x->buf = mem; x->memn = 2 * x->len; x->ok = 1;
        x->grace = (int)(CFX_SPACE_GRACE * fs);
        x->clr = 0; x->nz = x->grace;             /* starts idle; cleared before use, never here */
    }
    cfx_fecho_ctrl(x);
    x->d = x->dt;
}
static inline void cfx_fecho_set(cfx_fecho *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_fecho_param(cfx_fecho *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_fecho_ctrl(x); } }
static inline void cfx_fecho_bpm(cfx_fecho *x, float bpm)
{   if (bpm >= 60.0f && bpm <= 200.0f) x->bpm = bpm; }

static inline void cfx_fecho_process(cfx_fecho *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) {
            cfx_fecho_ctrl(x);
            if (x->ok) {
                if (x->a == 0.0f) {
                    if (x->nz < x->grace) x->nz += CFX_CTRL;
                    else if (x->clr < x->memn) {               /* idle: clear a little at a time */
                        int c = x->memn - x->clr < CFX_SPACE_CLR ? x->memn - x->clr : CFX_SPACE_CLR;
                        memset(x->buf + x->clr, 0, (size_t)c * sizeof *x->buf);
                        x->clr += c;
                    }
                } else {
                    if (x->nz >= x->grace) {                   /* leaving idle: clean start */
                        if (x->clr < x->memn) memset(x->buf + x->clr, 0, (size_t)(x->memn - x->clr) * sizeof *x->buf);
                        cfx_bq_clear(&x->f); cfx_bq_clear(&x->lp);
                        x->d = x->dt;
                    }
                    x->nz = 0; x->clr = 0;
                }
            }
        }
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (!x->ok || (x->a == 0.0f && x->nz >= x->grace)) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        x->d += (x->dt - x->d) * x->dk;
        int di = (int)x->d; float fr = x->d - (float)di;
        const float *p0 = x->buf + 2 * ((x->w - di) & x->mask), *p1 = x->buf + 2 * ((x->w - di - 1) & x->mask);
        float tl = p0[0] + fr * (p1[0] - p0[0]), tr = p0[1] + fr * (p1[1] - p0[1]);
        float *wp = x->buf + 2 * x->w;
        x->w = (x->w + 1) & x->mask;
        if (x->a == 0.0f) {                         /* grace: the tail goes on, output exact */
            wp[0] = cfx_den(x->fb * cfx_bq_l(&x->lp, tl));
            wp[1] = cfx_den(x->fb * cfx_bq_r(&x->lp, tr));
            out[2 * i] = l; out[2 * i + 1] = r;
            continue;
        }
        float fl = cfx_bq_l(&x->f, cfx_clamp(l, -CFX_IN_MAX, CFX_IN_MAX));
        float frr = cfx_bq_r(&x->f, cfx_clamp(r, -CFX_IN_MAX, CFX_IN_MAX));
        wp[0] = cfx_clamp(cfx_den(x->mix * fl + x->fb * cfx_bq_l(&x->lp, tl)), -CFX_FECHO_LIM, CFX_FECHO_LIM);
        wp[1] = cfx_clamp(cfx_den(x->mix * frr + x->fb * cfx_bq_r(&x->lp, tr)), -CFX_FECHO_LIM, CFX_FECHO_LIM);
        out[2 * i]     = cfx_den(l + x->eng * (fl + tl - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (frr + tr - r));
    }
}

/* ================================ TREMOLO ================================
 * d25, bank 4. A volume LFO in
 * time with the deck: left = smooth wobble (sine), right = chop (square, edges
 * smoothed over 1 ms). The rate steps with the knob, in four zones per side: left
 * 1, 1/2, 1/4, 1/8 beat per cycle, right 1/2, 1/4, 1/8, 1/16 beat, at the deck BPM
 * (128 until given). The cycle starts "on" when the knob leaves neutral; its phase
 * runs on through zone changes (no jump). It runs free: not locked to the beat
 * grid (*unconfirmed* whether that matters by ear).
 * PARAMETER = depth: 0.8 at centre, 0.3 full left, 1.0 full right (full chop). */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr;
    float s, eng, depth, inc, bpm, ph, sq, sqk;
    int zone, run;
} cfx_trem;
static inline void cfx_trem_ctrl(cfx_trem *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par), a = cfx_absf(s);
    x->s = s;
    x->eng = cfx_smoothstep(cfx_clamp(a * CFX_ENGAGE, 0.0f, 1.0f));
    x->depth = cfx_clamp(p < 0.0f ? 0.8f + 0.5f * p : 0.8f + 0.2f * p, 0.0f, 1.0f);
    int z = (int)(a * 4.0f); if (z > 3) z = 3;
    x->zone = z;
    float beats = (s < 0.0f ? 1.0f : 0.5f) / (float)(1 << z);       /* beats per cycle */
    float bpm = (x->bpm >= 30.0f && x->bpm <= 300.0f) ? x->bpm : 128.0f;
    x->inc = bpm / (60.0f * beats * x->fs);                         /* cycles per frame */
    if (s == 0.0f) x->run = 0;
    else if (!x->run) { x->run = 1; x->ph = 0.0f; x->sq = 1.0f; }  /* engage: start "on" */
}
static inline void cfx_trem_init(cfx_trem *x, float fs, float v)
{
    memset(x, 0, sizeof *x);
    x->fs = fs; x->bpm = 128.0f; x->sq = 1.0f;
    x->sqk = 1.0f - cfx_exp(-1.0f / (0.001f * fs));
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_trem_ctrl(x);
}
static inline void cfx_trem_set(cfx_trem *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_trem_param(cfx_trem *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_trem_ctrl(x); } }
static inline void cfx_trem_bpm(cfx_trem *x, float bpm) { if (bpm >= 30.0f && bpm <= 300.0f) x->bpm = bpm; }
static inline void cfx_trem_process(cfx_trem *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_trem_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (x->s == 0.0f) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        float g;
        if (x->s < 0.0f) {                                        /* wobble: 1 at phase 0 */
            float sn, cs; cfx_sincos(2.0f * CFX_PI * (x->ph < 0.5f ? x->ph : 1.0f - x->ph), &sn, &cs);   /* cos is even */
            g = 1.0f - x->depth * (0.5f - 0.5f * cs);
            x->sq = 1.0f;
        } else {                                                  /* chop: on for the first half */
            float t = x->ph < 0.5f ? 1.0f : 1.0f - x->depth;
            x->sq += (t - x->sq) * x->sqk;
            g = x->sq;
        }
        x->ph += x->inc; if (x->ph >= 1.0f) x->ph -= 1.0f;
        out[2 * i]     = cfx_den(l + x->eng * (l * g - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (r * g - r));
    }
}

/* ================================== ZIP ==================================
 * d25, bank 4, after the DJM-2000's ZIP: the pitch zips down
 * (left) or up (right) and snaps back, again and again. Each zip is one cycle of a
 * delay-line read head: down, the pitch falls smoothly from 1 to 2^-(2a) (2 octaves
 * at full left) and the head drifts behind; up, it rises to 2^(a) (1 octave at full
 * right) and the head catches up from behind. At the end of a cycle the head jumps
 * back to the start with a 5 ms cross-fade. Our choices (*unconfirmed* against the
 * DJM-2000): the up side, and PARAMETER = zip length: 1/2 beat at centre, 1 beat
 * full left, 1/8 beat full right, at the deck BPM (128 until given), set at the
 * start of each zip. Memory from the caller (cfx_zip_floats); the head never reads
 * further back than the audio written since initialize(). */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr, ok;
    float s, a, eng, bpm, lb;
    float *buf; int len, mask, w, filled;
    float d, u, du, oct, d0;             /* head delay (frames), cycle position, step, octaves at the end, start delay */
    float xd; int xn, xi;                /* cross-fade: old head delay, length, frames left */
    int run;
} cfx_zip;
#define CFX_ZIP_MAXS 0.6f                /* s of delay: a 1-beat zip at 60 BPM drifts 0.46 s */
static inline int cfx_zip_frames(float fs)
{
    int need = (int)(CFX_ZIP_MAXS * fs) + 8, len = 64;
    while (len < need) len <<= 1;
    return len;
}
static inline int cfx_zip_floats(float fs) { return 2 * cfx_zip_frames(fs); }
/* delay at cycle position u for octaves o at the end (cycle T frames): T * integral of (1 - 2^(o u)) */
static inline float cfx_zip_dly(float T, float o, float u)
{
    float k = o * 0.69314718f * u;                  /* T u (1 - (e^k - 1) / k) */
    if (cfx_absf(k) < 0.25f)                        /* series: no cancellation for small zips */
        return -T * u * k * (0.5f + k * (1.0f / 6 + k * (1.0f / 24 + k * (1.0f / 120 + k * (1.0f / 720)))));
    return T * (u - (cfx_exp2(o * u) - 1.0f) / (o * 0.69314718f));
}
static inline void cfx_zip_ctrl(cfx_zip *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par);
    x->s = s; x->a = cfx_absf(s);
    x->eng = cfx_smoothstep(cfx_clamp(x->a * CFX_ENGAGE, 0.0f, 1.0f));
    x->lb = p < 0.0f ? -1.0f - p : -1.0f - 2.0f * p;              /* log2 beats: 0 / -1 / -3 */
}
static inline void cfx_zip_start(cfx_zip *x)                       /* a new zip from here */
{
    float bpm = (x->bpm >= 30.0f && x->bpm <= 300.0f) ? x->bpm : 128.0f;
    float T = cfx_exp2(x->lb) * 60.0f / bpm * x->fs;
    x->oct = x->s < 0.0f ? -2.0f * x->a : x->a;
    x->du = 1.0f / T; x->u = 0.0f;
    /* up: start behind by what the climb makes up; down: start at 0 */
    x->d0 = x->oct > 0.0f ? -cfx_zip_dly(T, x->oct, 1.0f) : 0.0f;
    float lim = (float)(x->len - 4);
    if (x->d0 > lim) x->d0 = lim;
    if (x->d0 > (float)x->filled) x->d0 = (float)x->filled;
}
static inline void cfx_zip_init(cfx_zip *x, float fs, float v, float *mem, int cap)
{
    memset(x, 0, sizeof *x);
    x->fs = fs; x->bpm = 128.0f;
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    if (mem && cfx_zip_floats(fs) <= cap) {
        x->len = cfx_zip_frames(fs); x->mask = x->len - 1; x->buf = mem; x->ok = 1;
    }
    x->xn = (int)(0.005f * fs);
    cfx_zip_ctrl(x);
}
static inline void cfx_zip_set(cfx_zip *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_zip_param(cfx_zip *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_zip_ctrl(x); } }
static inline void cfx_zip_bpm(cfx_zip *x, float bpm) { if (bpm >= 30.0f && bpm <= 300.0f) x->bpm = bpm; }
static inline void cfx_zip_tap(const cfx_zip *x, float d, float *l, float *r)
{
    if (d < 0.0f) d = 0.0f;
    int di = (int)d; float fr = d - (float)di;
    const float *p0 = x->buf + 2 * ((x->w - 1 - di) & x->mask), *p1 = x->buf + 2 * ((x->w - 2 - di) & x->mask);
    *l = p0[0] + fr * (p1[0] - p0[0]); *r = p0[1] + fr * (p1[1] - p0[1]);
}
static inline void cfx_zip_process(cfx_zip *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_zip_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (!x->ok) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        float *wp = x->buf + 2 * x->w;                    /* always written: ready when engaged */
        wp[0] = cfx_clamp(cfx_den(l), -CFX_IN_MAX, CFX_IN_MAX); wp[1] = cfx_clamp(cfx_den(r), -CFX_IN_MAX, CFX_IN_MAX);
        x->w = (x->w + 1) & x->mask;
        if (x->filled < x->len - 4) x->filled++;
        if (x->s == 0.0f) { x->run = 0; out[2 * i] = l; out[2 * i + 1] = r; continue; }
        if (!x->run) { x->run = 1; cfx_zip_start(x); x->xd = 0.0f; x->xi = x->xn; }   /* fade in from the dry head */
        else if (x->u >= 1.0f) { x->xd = x->d; x->xi = x->xn; cfx_zip_start(x); }
        x->d = x->d0 + cfx_zip_dly(1.0f / x->du, x->oct, x->u);
        if (x->d > (float)(x->filled - 2)) x->d = (float)(x->filled - 2);   /* never older than written (interpolation reads one more) */
        if (x->d > (float)(x->len - 4)) x->d = (float)(x->len - 4);
        x->u += x->du;
        float yl, yr; cfx_zip_tap(x, x->d, &yl, &yr);
        if (x->xi > 0) {                                  /* cross-fade from the old head (held still) */
            float ol, orr; cfx_zip_tap(x, x->xd, &ol, &orr);
            float m = (float)x->xi / (float)x->xn;
            yl += m * (ol - yl); yr += m * (orr - yr);
            x->xi--;
        }
        out[2 * i]     = cfx_den(l + x->eng * (yl - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (yr - r));
    }
}

/* ============================= CLASSIC SWEEP =============================
 * d25, bank 4, after the DJM-600 / DJM-800 SWEEP idea: left = a notch
 * that sweeps down from 8 kHz next to neutral to 100 Hz at full left; right = a
 * band-pass that sweeps up from 200 Hz to 8 kHz, faded in over the first third of
 * the travel and lifted 6 dB (a narrow band is quieter than the full mix).
 * PARAMETER = bandwidth (ours; the DJM-600 has none): Q 2 at centre, 0.8 full left
 * (wide), 5 full right (narrow). Two filters in series on the notch side (deeper). */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr, side;
    float s, eng, mix;
    cfx_bq f1, f2;
} cfx_csweep;
static inline void cfx_csweep_ctrl(cfx_csweep *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par), a = cfx_absf(s);
    x->s = s;
    x->eng = cfx_smoothstep(cfx_clamp(a * CFX_ENGAGE, 0.0f, 1.0f));
    if (s == 0.0f) return;
    float Q = cfx_exp2(1.0f + (p < 0.0f ? 1.3219f * p : 1.3219f * p));   /* 0.8 / 2 / 5 */
    int bp = s > 0.0f;
    if (x->side != (bp ? 1 : -1)) { cfx_bq_clear(&x->f1); cfx_bq_clear(&x->f2); x->side = bp ? 1 : -1; }
    if (bp) {
        cfx_bq_set_nb(&x->f1, 1, 200.0f * cfx_exp2(5.321928f * a), Q, x->fs);
        x->mix = cfx_smoothstep(cfx_clamp(a * 3.0f, 0.0f, 1.0f));
    } else {
        cfx_bq_set_nb(&x->f1, 0, 8000.0f * cfx_exp2(-6.321928f * a), Q, x->fs);
        cfx_bq_coefs(&x->f2, &x->f1);
    }
}
static inline void cfx_csweep_init(cfx_csweep *x, float fs, float v)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_csweep_ctrl(x);
}
static inline void cfx_csweep_set(cfx_csweep *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_csweep_param(cfx_csweep *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_csweep_ctrl(x); } }
static inline void cfx_csweep_process(cfx_csweep *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_csweep_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (x->s == 0.0f) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        float cl = cfx_clamp(l, -CFX_IN_MAX, CFX_IN_MAX), cr = cfx_clamp(r, -CFX_IN_MAX, CFX_IN_MAX), yl, yr;
        if (x->s > 0.0f) {
            float bl = 2.0f * cfx_bq_l(&x->f1, cl), br = 2.0f * cfx_bq_r(&x->f1, cr);
            yl = cl + x->mix * (bl - cl); yr = cr + x->mix * (br - cr);
        } else {
            yl = cfx_bq_l(&x->f2, cfx_bq_l(&x->f1, cl));
            yr = cfx_bq_r(&x->f2, cfx_bq_r(&x->f1, cr));
        }
        out[2 * i]     = cfx_den(l + x->eng * (yl - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (yr - r));
    }
}

/* ================================= VOWEL =================================
 * d25, bank 4; our own idea. Three band-passes in parallel
 * at the first three formants of a vowel (levels 1, 0.7, 0.35), lifted 10 dB, mixed
 * in over the first third of the travel. The vowel moves with the knob: "ah" next to
 * neutral, through "oh" to "oo" at full left, through "eh" to "ee" at full right
 * (formant frequencies of an adult male voice, Peterson & Barney style averages;
 * interpolated on a log scale). PARAMETER = resonance: Q 6 at centre, 3 full left,
 * 12 full right. */
typedef struct {
    float fs;
    cfx_chase knob, par;
    int ctr, run;
    float s, eng, mix;
    cfx_bq f[3];
} cfx_vowel;
static const float CFX_VOWEL_F[5][3] = {        /* oo, oh, ah, eh, ee */
    { 300.0f, 870.0f, 2240.0f }, { 570.0f, 840.0f, 2410.0f }, { 730.0f, 1090.0f, 2440.0f },
    { 530.0f, 1840.0f, 2480.0f }, { 270.0f, 2290.0f, 3010.0f } };
static const float CFX_VOWEL_G[3] = { 1.0f, 0.7f, 0.35f };
#define CFX_VOWEL_MK 3.1623f                   /* +10 dB */
static inline void cfx_vowel_ctrl(cfx_vowel *x)
{
    float s = cfx_chase_step(&x->knob), p = cfx_chase_step(&x->par), a = cfx_absf(s);
    x->s = s;
    x->eng = cfx_smoothstep(cfx_clamp(a * CFX_ENGAGE, 0.0f, 1.0f));
    if (s == 0.0f) { x->run = 0; return; }
    if (!x->run) { for (int k = 0; k < 3; k++) cfx_bq_clear(&x->f[k]); x->run = 1; }
    x->mix = cfx_smoothstep(cfx_clamp(a * 3.0f, 0.0f, 1.0f));
    float pos = 2.0f + 2.0f * s;                  /* 0 oo .. 2 ah .. 4 ee */
    int i0 = (int)pos; if (i0 > 3) i0 = 3; if (i0 < 0) i0 = 0;
    float t = pos - (float)i0;
    float Q = 6.0f * cfx_exp2(p);
    for (int k = 0; k < 3; k++) {
        float f = CFX_VOWEL_F[i0][k] * cfx_exp2(t * cfx_log2(CFX_VOWEL_F[i0 + 1][k] / CFX_VOWEL_F[i0][k]));
        cfx_bq_set_nb(&x->f[k], 1, f, Q, x->fs);
    }
}
static inline void cfx_vowel_init(cfx_vowel *x, float fs, float v)
{
    memset(x, 0, sizeof *x);
    x->fs = fs;
    cfx_chase_init(&x->knob, fs, cfx_knob_amount(v));
    cfx_chase_init(&x->par, fs, 0.0f);
    cfx_vowel_ctrl(x);
}
static inline void cfx_vowel_set(cfx_vowel *x, float v) { x->knob.target = cfx_knob_amount(v); }
static inline void cfx_vowel_param(cfx_vowel *x, float p, int now)
{   x->par.target = cfx_clamp(p, -1.0f, 1.0f); if (now) { x->par.cur = x->par.target; cfx_vowel_ctrl(x); } }
static inline void cfx_vowel_process(cfx_vowel *x, const float *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        if (x->ctr == 0) cfx_vowel_ctrl(x);
        if (++x->ctr >= CFX_CTRL) x->ctr = 0;
        float l = in[2 * i], r = in[2 * i + 1];
        if (x->s == 0.0f) { out[2 * i] = l; out[2 * i + 1] = r; continue; }
        float cl = cfx_clamp(l, -CFX_IN_MAX, CFX_IN_MAX), cr = cfx_clamp(r, -CFX_IN_MAX, CFX_IN_MAX);
        float wl = 0.0f, wr = 0.0f;
        for (int k = 0; k < 3; k++) { wl += CFX_VOWEL_G[k] * cfx_bq_l(&x->f[k], cl); wr += CFX_VOWEL_G[k] * cfx_bq_r(&x->f[k], cr); }
        float yl = cl + x->mix * (CFX_VOWEL_MK * wl - cl), yr = cr + x->mix * (CFX_VOWEL_MK * wr - cr);
        out[2 * i]     = cfx_den(l + x->eng * (yl - l));
        out[2 * i + 1] = cfx_den(r + x->eng * (yr - r));
    }
}

#endif /* CFX_DSP_H */
