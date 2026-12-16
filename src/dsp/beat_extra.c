/* beat_extra.c -- XDJ-AZ extra Beat FX (Backspin & Rev Roll).
 *
 * Ported from the RRMODS beatx algorithm (GPL-3.0-or-later; see
 * THIRD_PARTY_NOTICES.md). Adaptations for the AZ pipeline:
 *   - the history ring is fed by the DSP graph from the beat-FX target
 *     channel's dry music (instead of the RR firmware's operateBeatEffect
 *     hook),
 *   - beat length and wet/dry depth are passed by the caller each block,
 *   - no logging, no allocation on the audio thread.
 *
 * Modes: 0 off (passthrough, ring not fed), 1 backspin, 2 rev roll.
 */
#include "beat_extra.h"
#include <string.h>

#define RING (1 << 18)                    /* frames: 5.9 s at 44.1 kHz */
#define MASK (RING - 1)
#define MAX_LEN_S 8.0f                   /* longest spin / roll slice */
#define MIN_SPIN_S 0.12f                 /* shortest backspin */
#define VMAX 3.0f                        /* backspin top reverse speed */
#define DEFAULT_SR 44100.0f

static float g_ring[RING][2];
static volatile uint32_t g_w;           /* next write frame */
static volatile int g_mode;             /* 0 none, 1 backspin, 2 rev roll */
static float g_sr = DEFAULT_SR;
/* backspin */
static double g_pos;                    /* read position (ring index, fractional) */
static float g_t, g_T;
/* rev roll */
static uint32_t g_anchor;
static uint32_t g_len, g_len_next, g_k;
static float g_mix;                    /* 0 dry .. 1 wet, 8 ms fades */

void beat_extra_init(void) {
  g_w = 0; g_mode = 0; g_sr = DEFAULT_SR;
  g_t = 0.f; g_T = 0.f; g_pos = 0; g_anchor = 0; g_len = 0; g_len_next = 0; g_k = 0;
  g_mix = 0.f;
}

void beat_extra_set_mode(int mode) {
  if (mode < 0 || mode > 2) mode = 0;
  if (mode != g_mode) {
    /* a new effect always starts fresh */
    g_mode = mode;
    g_t = 0.f; g_mix = 0.f;
  }
}

int beat_extra_mode(void) { return g_mode; }

static uint32_t len_frames(uint32_t ms, float min_s) {
  float f = (float)ms * g_sr / 1000.f, mx = MAX_LEN_S * g_sr, mn = min_s * g_sr;
  if (f > mx) f = mx;
  if (f < mn) f = mn;
  if (f < 64.f) f = 64.f;
  return (uint32_t)f;
}

static inline float rd(double pos, int ch)      /* linear interpolation in the ring */
{
  double fl = (double)(int64_t)pos;
  if (fl > pos) fl -= 1.0;
  float fr = (float)(pos - fl);
  uint32_t i = (uint32_t)(int64_t)fl & MASK;
  return g_ring[i][ch] + fr * (g_ring[(i + 1) & MASK][ch] - g_ring[i][ch]);
}

/* backspin speed after t frames of T: +1 -> -VMAX quickly, then slows to 0 */
static float spin_speed(float t, float T) {
  float A = 0.08f * g_sr;
  if (A > 0.25f * T) A = 0.25f * T;
  if (t < A) return 1.f - (1.f + VMAX) * (t / A);
  if (t >= T) return 0.f;
  float u = 1.f - (t - A) / (T - A);
  return -VMAX * u * u;
}

void beat_extra_feed(const Stereo *music, int n) {
  if (!g_mode || n <= 0) return;
  uint32_t w = g_w;
  for (int i = 0; i < n; i++) {
    g_ring[(w + (uint32_t)i) & MASK][0] = music[i].l;
    g_ring[(w + (uint32_t)i) & MASK][1] = music[i].r;
  }
  g_w = w + (uint32_t)n;
}

void beat_extra_run(const Stereo *in, Stereo *out, int n, int on,
                    float depth, uint32_t beat_ms) {
  if (n <= 0 || n > 4096) return;
  if (depth < 0.f) depth = 0.f;
  if (depth > 1.f) depth = 1.f;
  int x = g_mode;
  if (!in || !out) return;
  /* no effect active: exact passthrough */
  if (x == 0) {
    memcpy(out, in, (size_t)n * sizeof *out);
    g_mix = 0.f;
    return;
  }
  uint32_t bs = g_w - (uint32_t)n; /* ring frame of in[0] */
  if (on && g_mix <= 0.f) {         /* start of the effect */
    g_t = 0.f;
    g_T = (float)len_frames(beat_ms, MIN_SPIN_S);
    g_pos = (double)((bs - 1) & MASK) + (double)RING;
    g_anchor = bs - 1;
    g_len = g_len_next = len_frames(beat_ms, 0.f);
    g_k = 0;
  }
  if (on)
    g_len_next = len_frames(beat_ms, 0.f);
  float step = 1.f / (0.008f * g_sr); /* 8 ms fades */
  for (int i = 0; i < n; i++) {
    float l = in[i].l, r = in[i].r;
    if (on) { g_mix += step; if (g_mix > 1.f) g_mix = 1.f; }
    else { g_mix -= step; if (g_mix < 0.f) g_mix = 0.f; }
    float el = 0.f, er = 0.f;
    if (g_mix > 0.f) {
      if (x == 1) { /* BACKSPIN */
        if (g_t < g_T) {
          float g = 1.f, rest = (g_T - g_t) / g_T;
          if (rest < 0.15f) g = rest / 0.15f; /* fade out as it stops */
          el = g * rd(g_pos, 0);
          er = g * rd(g_pos, 1);
          g_pos += spin_speed(g_t, g_T);
          g_t += 1.f;
        }
      } else { /* REV ROLL */
        if (g_k >= g_len) { g_k = 0; g_len = g_len_next; }
        uint32_t f = (g_anchor - g_k) & MASK;
        float g = 1.f, fade = 0.003f * g_sr;
        if ((float)g_k < fade) g = (float)g_k / fade;
        else if ((float)(g_len - g_k) < fade) g = (float)(g_len - g_k) / fade;
        el = g * g_ring[f][0];
        er = g * g_ring[f][1];
        g_k++;
      }
    }
    float wet = g_mix * depth;
    out[i].l = l * (1.f - wet) + el * wet;
    out[i].r = r * (1.f - wet) + er * wet;
  }
}
