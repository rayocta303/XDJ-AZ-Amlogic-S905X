/* bfx_manager.h -- BeatManagerEcho: controller for the stock Beat FX echo.
 *
 * Tracks the selected effect (Off/Echo), target channel, beat division, and
 * wet/dry depth, and runs the effect-switch fade + beat-division mapping.
 * The Off state is kept alongside Echo so the echo tail can be deferred when
 * the effect is switched off. _process() is the audio-thread entry point;
 * _begin_round() arms it once per DSP-graph round. See bfx_manager.c.
 */
#ifndef LAB_BEAT_MANAGER_ECHO_H
#define LAB_BEAT_MANAGER_ECHO_H
#include "bfx_echo.h"
typedef struct {
 unsigned target,next_target,active,remembered,type,next_type,phase;
 EchoRamp fade,dry,long_ramp;float depth;
 unsigned beat,next_beat,quantize,force_change,previous_bypass,consumed;
 unsigned off_on;float off_depth;unsigned off_time,off_beat,off_max_time,off_max_beat,bfx_bpm;
} BeatManagerEcho;
void beat_manager_echo_init(BeatManagerEcho *);
void beat_manager_echo_set_beat(BeatManagerEcho *,EchoAudio *,EchoQuantize *,EchoPlayerFixture *,unsigned force_time);
void beat_manager_echo_process(BeatManagerEcho *,EchoAudio *,EchoQuantize *,EchoPlayerFixture *,Stereo *ring,Stereo *in,unsigned frames,unsigned bypass);
void beat_manager_begin_round(BeatManagerEcho *);
#endif
