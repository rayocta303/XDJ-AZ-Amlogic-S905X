/* bfx_native_map.h -- ONE rbp-native FX-position -> DJM A9 registry vocabulary.
 *
 * Every surface that can pick a Beat FX speaks rbp's OWN switch positions
 * (the high nibble of MIXER_OFF_FX_SEL, 0..13, in rbp's measured order -- see
 * docs/EP147_TELEMETRY.md and touch_shim.c's s_fx_names):
 *
 *   0 DELAY, 1 ECHO, 2 PING PONG, 3 SPIRAL, 4 HELIX, 5 REVERB, 6 FLANGER,
 *   7 PHASER, 8 FILTER, 9 TRIPLET FILTER, 10 TRANS, 11 ROLL,
 *   12 TRIPLET ROLL, 13 MOBIUS
 *
 * The CPU engine (bfx_fx.h) runs the DJM A9 *registry* (11 types, 0..10).
 * rbp's 14 native rows have no 1:1 core, so each row maps to the NEAREST
 * existing software core. This table is the single source of that mapping,
 * so the glass picker (touch_shim X11 + the dormant fx_zone/fx_paint
 * framebuffer picker) and the FLX6 slot buttons -- which all write the same
 * MIXER_OFF_FX_SEL register -- land on the SAME bfx_type the engine applies,
 * instead of three drifting vocabularies.
 *
 * Proprietary AZ wiring. This only translates an rbp position into a registry
 * id (the DSP cores are now the Soundpipe-based FxCore in src/dsp/fx/).
 * Header-only: static inline so the EP147 shim build and the flx6_controls
 * daemon each carry their own copy with no cross-.so link. No allocation,
 * no libm.
 */
#ifndef BFX_NATIVE_MAP_H
#define BFX_NATIVE_MAP_H

#include <stdint.h>

/* DJM A9 registry ids / Native XDJ-AZ types 1:1 mapping */
#define BFXN_OFF         0
#define BFXN_ECHO        1
#define BFXN_DELAY       2
#define BFXN_REVERB      3
#define BFXN_FLANGER     4
#define BFXN_TRANSIENT   5
#define BFXN_PITCH       6
#define BFXN_SPIRAL      7
#define BFXN_ROLL        8
#define BFXN_BACKSPIN    9
#define BFXN_REVROLL     10
#define BFXN_PING_PONG   11
#define BFXN_HELIX       12
#define BFXN_PHASER      13
#define BFXN_FILTER      14
#define BFXN_TRIP_FILTER 15
#define BFXN_TRIP_ROLL   16
#define BFXN_MOBIUS      17

static inline uint32_t bfx_native_to_registry(int native_pos) {
    static const uint32_t t[14] = {
        BFXN_DELAY,       /* 0  DELAY        */
        BFXN_ECHO,        /* 1  ECHO         */
        BFXN_PING_PONG,   /* 2  PING PONG    */
        BFXN_SPIRAL,      /* 3  SPIRAL       */
        BFXN_HELIX,       /* 4  HELIX        */
        BFXN_REVERB,      /* 5  REVERB       */
        BFXN_FLANGER,     /* 6  FLANGER      */
        BFXN_PHASER,      /* 7  PHASER       */
        BFXN_FILTER,      /* 8  FILTER       */
        BFXN_TRIP_FILTER, /* 9  TRIPLET FILTER */
        BFXN_TRANSIENT,   /* 10 TRANS        */
        BFXN_ROLL,        /* 11 ROLL         */
        BFXN_TRIP_ROLL,   /* 12 TRIPLET ROLL */
        BFXN_MOBIUS,      /* 13 MOBIUS       */
    };
    return (native_pos >= 0 && native_pos < 14) ? t[native_pos] : BFXN_OFF;
}

static inline const char *bfx_registry_name_r(int type) {
    static const char *const n[18] = {
        "Off", "Echo", "Delay", "Reverb", "Flanger", "Transient", "Pitch",
        "Spiral", "Roll", "Backspin", "Rev Roll", "Ping Pong", "Helix",
        "Phaser", "Filter", "Triplet Filter", "Triplet Roll", "Mobius"
    };
    return (type >= 0 && type < 18) ? n[type] : "Unknown";
}

/* rbp-native row name (0..13); the picker's glass label. NULL out of range. */
static inline const char *bfx_native_name_r(int pos) {
    static const char *const n[14] = {
        "DELAY", "ECHO", "PING PONG", "SPIRAL", "HELIX", "REVERB", "FLANGER",
        "PHASER", "FILTER", "TRIPLET FILTER", "TRANS", "ROLL", "TRIPLET ROLL",
        "MOBIUS"
    };
    return (pos >= 0 && pos < 14) ? n[pos] : 0;
}

#endif /* BFX_NATIVE_MAP_H */
