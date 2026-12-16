/* beat_extra.h -- XDJ-AZ extra Beat FX (Backspin & Rev Roll).
 *
 * Ported from the RRMODS beatx algorithm (GPL-3.0, see THIRD_PARTY_NOTICES.md).
 * Instead of hooking the RR firmware's BeatEffectManager vtable, the AZ
 * pipeline feeds the history ring from the DSP graph: call
 * beat_extra_feed() with the dry music of the current Beat FX target block,
 * then beat_extra_run() the extra effect after the stock LabBeatFx block.
 *
 * Modes: 0 = off (stock behavior only), 1 = backspin, 2 = rev roll.
 * Audio thread: no locks, no allocation, no logging.
 */
#ifndef BEAT_EXTRA_H
#define BEAT_EXTRA_H
#include <stdint.h>
#include "lab_common.h"

void beat_extra_init(void);                       /* call once, outside audio */
void beat_extra_set_mode(int mode);                /* 0/1/2, control thread */
int  beat_extra_mode(void);

/* Feed the dry music of the block that will go through the stock Beat FX
 * (the offer-target channel's block). Call for every 64-frame block while
 * a mode is active; no-op when mode == 0. Audio thread. */
void beat_extra_feed(const Stereo *music, int n);

/* Run the extra effect on the stock output: rewrites 'out' to F (the whole
 * sound we want), keeping the wet/dry mix of the stock 'out'.
 *  on   = Beat FX is currently on (drives the effect start / stop fades),
 *  depth = wet/dry (0..1), beat_ms = current beat length in ms. Audio thread. */
void beat_extra_run(const Stereo *in, Stereo *out, int n, int on,
                    float depth, uint32_t beat_ms);

#endif
