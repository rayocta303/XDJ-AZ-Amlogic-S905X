#ifndef XDJ_AZ_SHM_H
#define XDJ_AZ_SHM_H

#include <stdint.h>
#include <stdbool.h>

#define XDJ_AZ_SHM_FILE "/xdj_az_shared"
#define XDJ_AZ_SHM_MAGIC 0x415A5348u /* 'AZSH' */

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;         /* XDJ_AZ_SHM_MAGIC */
    uint32_t version;       /* 1 */
    uint32_t seq;           /* Incremented on updates */
    
    /* Audio VU meter levels computed from live PCM audio samples (0x00..0x7F) */
    uint8_t  vu_channel[4]; /* Decks 1, 2, 3, 4 (CC 2 value for FLX6) */
    uint8_t  vu_master_l;   /* Master Left (0..127) */
    uint8_t  vu_master_r;   /* Master Right (0..127) */
    uint8_t  vu_cue_l;      /* Headphone Cue Left */
    uint8_t  vu_cue_r;      /* Headphone Cue Right */
    
    /* Track Loaded Flags from EP147 */
    uint8_t  track_loaded[4]; /* 1 if deck has track loaded */
    
    /* EP147 Hardware MOSI LED & Jog buffers (152 bytes each) */
    uint32_t mosi_size[4];    /* [0]=ErP, [1]=Deck2, [2]=Mixer, [3]=Deck1 */
    uint8_t  mosi_buf[4][152];
    uint32_t mosi_count[4];

    /* DSP Mixer & FX Controls (from FLX6 hardware controls) */
    float    channel_gain[4];       /* Channel 1..4 Volume fader (0.0..1.0) */
    int8_t   cross_assign[4];       /* Crossfader assign: -1 (A), 0 (THRU), 1 (B) */
    float    cross_position;        /* Crossfader position (0.0 A .. 1.0 B) */
    float    master_gain;           /* Master Volume (0.0 .. 1.0) */
    float    headphones_gain;       /* Headphone Volume (0.0 .. 1.0) */
    float    cue_master_mix;        /* Headphone Mix (0.0 CUE .. 1.0 MASTER) */
    uint8_t  cue_mask;              /* Headphone Cue bitmask: bit 0=Ch1, 1=Ch2, 2=Ch3, 3=Ch4, 4=Master */

    /* 3-Band EQ per channel (High, Mid, Low: 0.0..1.0, 0.5=center 0dB) */
    float    eq_high[4];
    float    eq_mid[4];
    float    eq_low[4];
    uint8_t  eq_mode[4];            /* 0=EQ, 1=Isolator */

    /* Sound Color FX per channel (flat 7-type Pioneer list, see cfx_bank.h:
     * CFX_OFF..CFX_GCOMP = 0..7, 0 = Off).
     * cfx_bank is retired (kept for layout stability; always 0). */
    uint8_t  cfx_bank;
    uint8_t  cfx_type[4];
    float    cfx_color[4];          /* 0.0..1.0 (0.5=center off) */
    float    cfx_param[4];          /* 0.0..1.0 parameter */

    /* DJM A9 Beat-FX type selected on the master bus (see bfx_fx.h,
     * 18-id native registry BFX_OFF..BFX_MOBIUS). Driven by the FLX6 FX
     * selector; the FxCore-backed engine applies it on the master bus.
     * Default 0 (Off). */
    uint8_t  bfx_type;
    /* Extra Beat FX: 0 = off, 1 = Backspin, 2 = Rev Roll (retired in the
     * FxCore engine; kept for layout stability, always 0). */
    uint8_t  beat_extra_mode;
    /* Beat FX power (ON/OFF button) mirrored by the FLX6 bridge; gates the
     * extra Beat FX effects so they only fire while Beat FX is on. 0/1. */
    uint8_t  bfx_power;
    /* Extra Beat FX wet/dry depth (0.0 dry .. 1.0 wet), mirrors K_DEPTH.
     * Default 1.0 (fully wet). */
    float    bfx_depth;
    /* One beat length in ms used by the extra Beat FX (spin / roll length).
     * Default 1000 (120 BPM). */
    uint32_t bfx_beat_ms;

    uint32_t dsp_seq;               /* Incremented on DSP control updates */

    /* Playhead position in samples and transport telemetry from EP147 */
    int64_t  playhead_pos[4];       /* Cumulative samples rendered (supports negative lead-in) */
    uint8_t  is_playing[4];         /* 1 if audio output actively playing */
    uint8_t  is_sync[4];            /* 1 if Beat Sync enabled */
    uint8_t  is_master[4];          /* 1 if Master Deck */
    uint8_t  is_looping[4];         /* 1 if Loop active / loop adjust */

    /* Beat FX telemetry (1 FX global, radio all). u16 block first, then u8,
     * so 16-bit fields stay aligned on aarch64. Written on the control path
     * (flx6_controls / subucom_emu) unless noted; bfx_delta is written by
     * the audio thread. */
    uint16_t bfx_bpm;               /* Live panel FX-AUTO BPM x10; 0 = invalid
                                     * (fallback 120 BPM basis). Read from
                                     * mosi_buf[2] bytes 88..89 LE. */
    uint16_t bfx_delta;             /* RMS pre/post Beat FX engine, 0..32767.
                                     * Non-zero = effect actually processing. */
    uint8_t  bfx_channel;           /* 0..3 = CH1..4 strip insert, 4 = MASTER */
    uint8_t  bfx_quantize_on;       /* Quantize latch (on = FX engages at beat
                                     * grid via bfx_pending_on) */
    uint8_t  bfx_pending_on;        /* FX engage queued, waiting for beat grid */
    uint8_t  bfx_beat_idx;          /* 0..11 into the 12-preset beat ladder */
    uint8_t  bfx_active_rack;       /* 0/1 = FLX6 FX Unit 1/2 (last touched) */

    /* Crossfader curve selector (PARITY_PLAN A3). Appended last so every
     * existing field keeps its offset (pack(1) total grows 862 -> 866).
     * 0 = SHARP, 1 = MID (equal-power, the default), 2 = MID_HALF. Written
     * by the control thread (ctrl_router_set_xfader_curve); read by the DSP.
     * Seed default = 1. */
    int      xfader_curve;
} xdj_az_shared_t;
#pragma pack(pop)

#endif /* XDJ_AZ_SHM_H */
