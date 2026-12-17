/*
 * flx6_bridge.c -- Implementation of bridge functions connecting map_flx6
 *                  to XDJ-AZ Subucom SPI emulation and Shared Memory Audio DSP.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>
#include <stdarg.h>
#include <math.h>

#include "ctrl_map.h"
#include "ctrl_router.h"
#include "flx6_bridge.h"
#include "rbp_led.h"
#include "xdj_az_abi64.h"
#include "xdj_az_shm.h"
#include "bfx_native_map.h"

#define UDP_TARGET_IP      "127.0.0.1"
#define UDP_TARGET_PORT    9999

uint32_t g_dummy_mixer_route[4] = {0, 1, 2, 3};

/* DJM A9 Beat-FX registry types (mirror src/dsp/bfx/bfx_fx.h BFX_* values;
 * kept local so the controller layer does not link against the DSP). */
enum { BFX_OFF = 0, BFX_ECHO = 1, BFX_DELAY = 2, BFX_REVERB = 3, BFX_FLANGER = 4,
       BFX_TRANSIENT = 5, BFX_PITCH = 6, BFX_SPIRAL = 7, BFX_ROLL = 8, BFX_BACKSPIN = 9,
       BFX_REVROLL = 10 };

/* 1-FX-global radio layout (6 slots across the two FLX6 racks; RRMODS cores
 * all exist, no new effect type):
 *   Rack 1 (FX Unit 1): Echo / Reverb / Spiral
 *   Rack 2 (FX Unit 2): Transient / Roll / Flanger
 *
 * The slot fx_type is the rbp-native switch position (the value written to the
 * MIXER_OFF_FX_SEL register), so it flows through the SAME mapping as the
 * glass picker (bfx_native_map.h). A glass "Echo" and the FLX6 "Echo" button
 * therefore select the identical engine effect instead of two drifting tables.
 * The 6 chosen slots hold the native positions that map to the six
 * hardware-representable effects:
 *   R1: Echo(1) / Reverb(5) / Spiral(3)
 *   R2: Transient(10) / Roll(11) / Flanger(6) */
int flx6_bfx_to_registry(int native_pos) {
    return (int)bfx_native_to_registry(native_pos);
}

/* Human-readable display name for a DJM A9 Beat-FX registry id (derived from
 * bfx_type, kept out of SHM so the struct stays numeric). Used in logs / the
 * panel name cell. Delegates to the shared vocabulary in bfx_native_map.h. */
const char *bfx_registry_name(unsigned type) {
    return bfx_registry_name_r((int)type);
}

/* XDJ-AZ *native* name for an rbp-native FX-switch position (0..13) -- the
 * same word the on-screen glass picker (fx_zone.c) prints, so logs stay in
 * sync with the UI / FX list. Delegates to bfx_native_map.h. */
const char *bfx_native_name(int native_pos) {
    return bfx_native_name_r(native_pos);
}

static int g_sock_fd = -1;
static struct sockaddr_in g_udp_addr;

static int g_midi_fd = -1;
static pthread_mutex_t g_midi_lock = PTHREAD_MUTEX_INITIALIZER;

static xdj_az_shared_t *g_shm = NULL;
static int g_shm_fd = -1;

/* Hardware Subucom SPI Frames */
static uint8_t g_frame_mixer[SUBUCOM_FRAME_SIZE];
static uint8_t g_frame_erp[SUBUCOM_FRAME_SIZE];
static uint8_t g_frame_deck1[SUBUCOM_FRAME_SIZE]; /* Left deck (Decks 1 & 3) */
static uint8_t g_frame_deck2[SUBUCOM_FRAME_SIZE]; /* Right deck (Decks 2 & 4) */

/* Deck & Player state */
static bool g_play_state[4] = {false, false, false, false};
static bool g_track_loaded[4] = {true, true, true, true};
static bool s_jog_touched[4] = {false, false, false, false};
/* Owned Beat-FX engage state. The DSP is gated by this (published to SHM as
 * bfx_power), not by reading back the local g_frame_mixer copy: that copy is
 * sent to subucom_emu over UDP and drifts from the emu's own frame (EP147 UI
 * toggles hit the emu via touch_shim, never the bridge), so the local FX_ON
 * bit desyncs and the effect "won't turn on". The bridge's intent is the
 * source of truth. */
static bool s_bfx_engaged = false;
/* Which FLX6 FX Unit (0=Rack 1 / 1=Rack 2) last touched the global FX.
 * Published to SHM as bfx_active_rack; last-touched rack owns the display
 * (name / channel / beat label). */
static int s_bfx_active_rack = 0;

static void bfx_publish_beat_ms(void);
static uint16_t s_last_period[4] = {JOG_STOPPED, JOG_STOPPED, JOG_STOPPED, JOG_STOPPED};
static uint8_t g_browse_ctr = 128;

static int g_xfader_assign[4] = { -1, 1, -1, 1 }; /* Ch1/3 -> A, Ch2/4 -> B */
static int g_xfader_curve = 1;
static float g_xfader_pos = 0.5f;

static inline void local_set10(uint8_t *f, size_t hi, size_t lo, uint8_t shift, uint16_t v) {
    if (v > 1023) v = 1023;
    f[hi] = (uint8_t)(v >> 2);
    f[lo] = (uint8_t)((f[lo] & ~(0x03 << shift)) | (((v & 0x03) << shift)));
}

static void send_bus_frame(uint8_t bus_id, const uint8_t *frame) {
    if (g_sock_fd < 0 || !frame) return;
    uint8_t packet[1 + SUBUCOM_FRAME_SIZE];
    packet[0] = bus_id;
    memcpy(packet + 1, frame, SUBUCOM_FRAME_SIZE);
    sendto(g_sock_fd, packet, sizeof(packet), 0, (struct sockaddr*)&g_udp_addr, sizeof(g_udp_addr));
}

/* Forward a BFX control to the EP147 process so its on-screen panel
 * (SPI frame via subucom_set_bfx_*) repaints: the daemon's own
 * ctrl_router writes are engine/SHM-only; the EP147 UI is driven by the
 * emu's exported subucom_set_bfx_* API (UDP 9999, [0xBF, cmd, val]).
 * Commands: 1 = set_bfx_type (native pos 0..13), 8 = set_bfx_fraction
 * (glass preset value). No SHM is written by these -- ctrl_router stays
 * the single P0 writer. Idempotent: a glass pick that already repainted
 * the frame is re-sent with the same value, harmless. */
static void bfx_fwd_emu(uint8_t cmd, uint8_t val) {
    if (g_sock_fd < 0)
        return;
    uint8_t pkt[3] = { 0xBF, cmd, val };
    sendto(g_sock_fd, pkt, sizeof(pkt), 0, (struct sockaddr*)&g_udp_addr, sizeof(g_udp_addr));
}

/* Daemon beat-fraction index (0..8, s_bfx_fractions table) -> glass preset
 * value (touch_shim s_bfx_presets numbering): 1/16=1, 1/8=3, 1/4=5,
 * 1/2=7, 3/4=9, 1=10, 2=12, 4=14, 8=16. */
/* Daemon fraction index (0..11, s_bfx_fractions ladder) -> glass preset
 * value (touch_shim s_bfx_presets numbering): 1/16=1, 1/8=3, 1/4=5,
 * 1/3=6, 1/2=7, 2/3=8, 3/4=9, 1=10, 2=12, 4=14, 8=16, 16=17. */
static uint8_t bfx_frac_to_preset(int idx) {
    static const uint8_t t[12] = { 1, 3, 5, 6, 7, 8, 9, 10, 12, 14, 16, 17 };
    return (idx >= 0 && idx < 12) ? t[idx] : 7;
}

void klog(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    fflush(stdout);
}

unsigned long long shim_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ULL + (unsigned long long)ts.tv_nsec / 1000000ULL;
}

int cc_to_10bit(int v) {
    if (v < 0) v = 0;
    if (v > 127) v = 127;
    return (v * 1023) / 127;
}

int env_num(const char *name, int def) {
    const char *s = getenv(name);
    if (!s || !s[0]) return def;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    return (end && *end == '\0') ? (int)v : def;
}

double env_dnum(const char *name, double def) {
    const char *s = getenv(name);
    if (!s || !s[0]) return def;
    char *end = NULL;
    double v = strtod(s, &end);
    return (end && *end == '\0') ? v : def;
}

int env_on(const char *name, int def) {
    const char *s = getenv(name);
    if (!s || !s[0]) return def;
    if (strcmp(s, "1") == 0 || strcasecmp(s, "true") == 0 || strcasecmp(s, "yes") == 0) return 1;
    if (strcmp(s, "0") == 0 || strcasecmp(s, "false") == 0 || strcasecmp(s, "no") == 0) return 0;
    return def;
}

int midi_note(int midi_ch, int note, int val) {
    if (g_midi_fd < 0) return -1;
    uint8_t m[3] = { (uint8_t)(0x90 | (midi_ch & 0x0F)), (uint8_t)(note & 0x7F), (uint8_t)(val & 0x7F) };
    pthread_mutex_lock(&g_midi_lock);
    ssize_t n = write(g_midi_fd, m, 3);
    pthread_mutex_unlock(&g_midi_lock);
    return (n == 3) ? 0 : -1;
}

int midi_cc(int midi_ch, int cc, int val) {
    if (g_midi_fd < 0) return -1;
    uint8_t m[3] = { (uint8_t)(0xB0 | (midi_ch & 0x0F)), (uint8_t)(cc & 0x7F), (uint8_t)(val & 0x7F) };
    pthread_mutex_lock(&g_midi_lock);
    ssize_t n = write(g_midi_fd, m, 3);
    pthread_mutex_unlock(&g_midi_lock);
    return (n == 3) ? 0 : -1;
}

void az_bridge_set_midi_fd(int fd) {
    pthread_mutex_lock(&g_midi_lock);
    g_midi_fd = fd;
    pthread_mutex_unlock(&g_midi_lock);
}

void az_bridge_init(void) {
    memcpy(g_frame_mixer, az_frame_spi3_mixer, SUBUCOM_FRAME_SIZE);
    memcpy(g_frame_erp,   az_frame_spi1_erp,   SUBUCOM_FRAME_SIZE);
    memcpy(g_frame_deck1, az_frame_spi5_deck,  SUBUCOM_FRAME_SIZE);
    memcpy(g_frame_deck2, az_frame_spi2_deck,  SUBUCOM_FRAME_SIZE);
    g_browse_ctr = 128;

    /* Initialize Deck selection (Deck 1 Left, Deck 2 Right): idle frames have no buttons held */

    /* Initialize Deck jog frames stopped (period 0xFFFF, touch released) */
    g_frame_deck1[9] = JOG_TOUCH_RELEASE;
    g_frame_deck1[12] = 0xFF;
    g_frame_deck1[13] = 0xFF;

    g_frame_deck2[9] = JOG_TOUCH_RELEASE;
    g_frame_deck2[12] = 0xFF;
    g_frame_deck2[13] = 0xFF;

    /* UDP client socket to subucom_emu */
    g_sock_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_sock_fd >= 0) {
        memset(&g_udp_addr, 0, sizeof(g_udp_addr));
        g_udp_addr.sin_family = AF_INET;
        g_udp_addr.sin_port = htons(UDP_TARGET_PORT);
        inet_pton(AF_INET, UDP_TARGET_IP, &g_udp_addr.sin_addr);

        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        send_bus_frame(SUBUCOM_BUS_DECK1, g_frame_deck1);
        send_bus_frame(SUBUCOM_BUS_DECK2, g_frame_deck2);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
    }

    /* Shared Memory setup */
    g_shm_fd = shm_open(XDJ_AZ_SHM_FILE, O_RDWR, 0666);
    if (g_shm_fd < 0) g_shm_fd = open("/dev/shm/xdj_az_shared", O_RDWR, 0666);
    if (g_shm_fd < 0) {
        g_shm_fd = shm_open(XDJ_AZ_SHM_FILE, O_CREAT | O_RDWR, 0666);
        if (g_shm_fd < 0) g_shm_fd = open("/dev/shm/xdj_az_shared", O_CREAT | O_RDWR, 0666);
        if (g_shm_fd >= 0) {
            int fr = ftruncate(g_shm_fd, sizeof(xdj_az_shared_t));
            (void)fr;
        }
    }
    if (g_shm_fd >= 0) {
        void *p = mmap(NULL, sizeof(xdj_az_shared_t), PROT_READ | PROT_WRITE, MAP_SHARED, g_shm_fd, 0);
        if (p != MAP_FAILED) {
            g_shm = (xdj_az_shared_t*)p;
        }
    }
    /* Route the generic DSP-control publish layer through the controller's
     * SHM handle. flx6_bridge now writes those fields only via ctrl_router
     * (transport telemetry + subucom/MIDI hardware stays here). */
    ctrl_router_attach_shm(g_shm);

    /* Seed the DSP beat-fraction so the BPM-synced Beat-FX cores start with a
     * sensible beat length instead of the SHM default (which locks ~120 BPM).
     * Default s_bfx_frac_idx = 3 = 1/2 beat -> 250 ms. */
    bfx_publish_beat_ms();
    /* Repaint the EP147 panel's beat division to the daemon's default so the
     * hardware and the on-screen panel agree from boot. The engine is the
     * source of truth, so push the daemon's fraction (default idx 7 =
     * 1 beat -> glass preset 10) into the emu panel. Best effort: the emu's
     * 9999 listener may not be up until EP147 starts. */
    bfx_fwd_emu(8, 10);
}

/* Mixer Engine setters/getters */
void *mixer_engine(void) {
    return (void*)1; /* Non-null handle */
}

static float s_channel_fader[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

void me_set_channel_fader(int input, float f) {
    if (input < 0 || input >= 4) return;
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    s_channel_fader[input] = f;
    uint16_t fader10 = (uint16_t)(f * 1023.0f);

    if (input == 0)      local_set10(g_frame_mixer, MX_REG_CH1_FADER, fader10);
    else if (input == 1) local_set10(g_frame_mixer, MX_REG_CH2_FADER, fader10);
    else if (input == 2) local_set10(g_frame_mixer, MX_REG_CH3_FADER, fader10);
    else if (input == 3) local_set10(g_frame_mixer, MX_REG_CH4_FADER, fader10);
    send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);

    ctrl_router_set_channel_gain(input, f);
}

float me_get_channel_fader(int input) {
    if (input >= 0 && input < 4) return s_channel_fader[input];
    return 1.0f;
}

void me_set_crossfader(float f) {
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    g_xfader_pos = f;
    uint16_t xfader10 = (uint16_t)(f * 1023.0f);
    local_set10(g_frame_mixer, MX_REG_CROSSFADER, xfader10);
    send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);

    ctrl_router_set_crossfader(f);
}

float me_get_crossfader(void) {
    return g_xfader_pos;
}

void me_set_crossfader_assign(int input, int assign) {
    if (input < 0 || input >= 4) return;
    /* assign: 0 = Thru, 1 = A (-1), 2 = B (+1) */
    int val = (assign == 1) ? -1 : (assign == 2 ? 1 : 0);
    g_xfader_assign[input] = val;
    ctrl_router_set_cross_assign(input, (int8_t)val);
}

int me_get_crossfader_assign(int input) {
    if (input < 0 || input >= 4) return 0;
    int val = g_xfader_assign[input];
    return (val < 0) ? 1 : (val > 0 ? 2 : 0);
}

void me_set_crossfader_curve(int curve) {
    g_xfader_curve = curve;
}

int me_get_crossfader_curve(void) {
    return g_xfader_curve;
}

void me_set_cue(int idx, int on) {
    if (idx < 0 || idx >= 4) return;
    ctrl_router_set_cue(idx, on);
    uint8_t cue_masks[4] = {MIXER_MASK_CUE1, MIXER_MASK_CUE2, MIXER_MASK_CUE3, MIXER_MASK_CUE4};
    if (on) g_frame_mixer[MIXER_OFF_BTN_ROW1] |= cue_masks[idx];
    else    g_frame_mixer[MIXER_OFF_BTN_ROW1] &= ~cue_masks[idx];
    send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
}

int me_get_cue(int idx) {
    if (g_shm && idx >= 0 && idx < 4) {
        return (g_shm->cue_mask & (1 << idx)) ? 1 : 0;
    }
    return 0;
}

void me_set_master_cue(int on) {
    ctrl_router_set_master_cue(on);
    if (on) g_frame_mixer[MIXER_OFF_BTN_ROW2] |= MIXER_MASK_MASTER_CUE;
    else    g_frame_mixer[MIXER_OFF_BTN_ROW2] &= ~MIXER_MASK_MASTER_CUE;
    send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
}

int me_get_master_cue(void) {
    if (g_shm) {
        return (g_shm->cue_mask & 0x10) ? 1 : 0;
    }
    return 0;
}

/* Active deck tracking (Left: 0 or 2, Right: 1 or 3) */
static int s_active_deck[2] = { 0, 1 };

/* Deferred deck-select pulse (non-blocking): flx6_switch_deck() presses the
 * ERP select bit immediately and records the time to release it; the 50 Hz
 * tick worker (flx6_switch_deck_tick) performs the release 25 ms later, so
 * the MIDI main loop never blocks on a sleep. */
static int s_pending_switch_off = 0;
static unsigned long long s_pending_switch_at = 0;

int flx6_get_active_deck(int side) {
    if (side < 0 || side > 1) return 0;
    return s_active_deck[side];
}

void flx6_switch_deck(int deck) {
    if (deck < 0 || deck >= 4) return;
    int side = (deck == 0 || deck == 2) ? 0 : 1;
    s_active_deck[side] = deck;

    /* Native Subucom ERP selection pulses (verified from az-runtime-lab DECK-LOAD.md:241-245)
     * Deck 1: byte 8 bit 0
     * Deck 3: byte 9 bit 0
     * Deck 2: byte 16 bit 0
     * Deck 4: byte 17 bit 0
     */
    int offset = 8;
    if (deck == 0) offset = 8;
    else if (deck == 2) offset = 9;
    else if (deck == 1) offset = 16;
    else if (deck == 3) offset = 17;

    /* Ensure other deck select buttons on this side are released */
    if (side == 0) {
        g_frame_erp[8] &= ~0x01;
        g_frame_erp[9] &= ~0x01;
    } else {
        g_frame_erp[16] &= ~0x01;
        g_frame_erp[17] &= ~0x01;
    }

    g_frame_erp[offset] |= 0x01;
    send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);

    /* Non-blocking pulse: the 25 ms release is deferred to flx6_switch_deck_tick()
     * so the MIDI main loop never blocks. */
    s_pending_switch_off = offset;
    s_pending_switch_at = shim_now_ms() + 25;

    klog("[flx6_bridge] Switched side %d to DECK %d (ERP byte %d bit 0 pulse, release deferred)\n",
         side + 1, deck + 1, offset);
}

/* Called from the 50 Hz tick worker: releases a deferred deck-select pulse. */
void flx6_switch_deck_tick(void) {
    if (s_pending_switch_at == 0) return;
    if (shim_now_ms() < s_pending_switch_at) return;
    s_pending_switch_at = 0;
    if (s_pending_switch_off >= 8 && s_pending_switch_off <= 17) {
        g_frame_erp[s_pending_switch_off] &= ~0x01;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
    }
    s_pending_switch_off = 0;
}

/* Playback and track query functions */
int rbp_is_playing(int deck) {
    if (deck < 0 || deck >= 4) return 0;
    if (g_shm && g_shm->is_playing[deck]) return 1;
    return g_play_state[deck] ? 1 : 0;
}

int rbp_is_loaded(int deck) {
    if (deck < 0 || deck >= 4) return 1;
    if (g_shm && g_shm->track_loaded[deck]) return 1;
    return g_track_loaded[deck] ? 1 : 0;
}

long rbp_get_playing_pos(int deck) {
    if (deck >= 0 && deck < 4 && g_shm && g_shm->track_loaded[deck]) {
        return (long)(g_shm->playhead_pos[deck]);
    }
    return 0;
}

int rbp_has_arrived_at_end(int deck) {
    (void)deck;
    return 0;
}

/* Beat-division ladder -- MUST match the on-screen glass panel's 12-preset
 * ladder (touch_shim s_bfx_presets {1,3,5,6,7,8,9,10,12,14,16,17}, division
 * 1/16,1/8,1/4,1/3,1/2,2/3,3/4,1,2,4,8,16). The daemon steps THIS ladder so
 * the physical FLX6 BEAT < / > buttons move the same division the panel
 * shows. A 9-entry table (no 1/3, 2/3, 16) used to drift from the panel's
 * ladder, so hardware and screen jumped apart. */
static const int s_bfx_fractions[12][2] = {
    {1, 16}, {1, 8}, {1, 4}, {1, 3}, {1, 2}, {2, 3},
    {3, 4},  {1, 1}, {2, 1}, {4, 1}, {8, 1}, {16, 1}
};
static int s_bfx_frac_idx = 7; /* Default: 1 beat (glass preset 10), matching the
                                * app's on-screen boot division. 500 ms @120 BPM. */

/* Active Sound Color FX bank (0..3). The 3 physical Sound Color buttons
 * drive slots 1..3 of the active bank; the 4th button toggles the bank.
 * type = bank*4 + slot (see cfx_bank.h). 0 = Off. */
static int s_cfx_bank = 0;

static unsigned cfx_slot_type(unsigned slot) {
    return (unsigned)s_cfx_bank * 4u + slot;
}

/* Apply a Sound Color FX type to every channel and refresh shared memory. */
static void cfx_publish(unsigned type) {
    ctrl_router_publish_cfx(type, s_cfx_bank);
}

int rbp_beatfx_numer(void) {
    if (s_bfx_frac_idx >= 0 && s_bfx_frac_idx < 12) return s_bfx_fractions[s_bfx_frac_idx][0];
    return 1;
}
int rbp_beatfx_denom(void) {
    if (s_bfx_frac_idx >= 0 && s_bfx_frac_idx < 12) return s_bfx_fractions[s_bfx_frac_idx][1];
    return 2;
}
int rbp_beatfx_on(void) {
    return s_bfx_engaged ? 1 : 0;
}

/* Set the local FX_SEL ON bit absolutely (not a blind XOR) so the local copy
 * we forward to subucom_emu stays consistent with the owned engage state. */
static void bfx_set_fx_on_bit(int on) {
    if (on) g_frame_mixer[MIXER_OFF_FX_SEL] |= MIXER_MASK_FX_ON;
    else    g_frame_mixer[MIXER_OFF_FX_SEL] &= (uint8_t)~MIXER_MASK_FX_ON;
    send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
}

/* Base full-beat length (ms) used when no live panel BPM is available:
 * 120 BPM -> 500 ms. The selected fraction then shortens/lengthens it. */
#define BFX_BASE_BEAT_MS 500u

/* Live-BPM source: the panel FX-AUTO BPM that EP147 publishes to SHM
 * (bfx_bpm = BPM*10, 0 = invalid). When valid it drives the beat length;
 * when absent we fall back to the 120 BPM basis above. */
static uint16_t s_bfx_last_bpm_x10 = 0;

/* Quantize pending-on: with quantize latched, an FX engage is deferred until
 * the local beat clock reaches the next grid line (one full beat from the
 * press is a grid-locked approximation). Driven by flx6_bfx_tick(). */
static bool s_bfx_pending = false;
static unsigned long long s_bfx_pending_at = 0;

/* Publish the currently-selected beat fraction to the DSP engine as the
 * beat length used by the BPM-synced cores (echo / flanger / roll) and the
 * spin / rev-roll slice. Called on every BEAT </> step and on panel-BPM
 * change (flx6_bfx_tick). */
static void bfx_publish_beat_ms(void) {
    int num = rbp_beatfx_numer();
    int den = rbp_beatfx_denom();
    if (num < 1 || den < 1) num = 1, den = 1;
    uint32_t full_ms;
    if (g_shm && g_shm->bfx_bpm > 0) {
        /* bfx_bpm = BPM*10 -> full beat = 60000/BPM = 600000/bpm_x10 ms. */
        full_ms = 600000u / (uint32_t)g_shm->bfx_bpm;
        if (full_ms < 100) full_ms = 100;   /* 600 BPM sanity floor */
    } else {
        full_ms = BFX_BASE_BEAT_MS;         /* 120 BPM fallback */
    }
    uint32_t beat_ms = (full_ms / (uint32_t)den) * (uint32_t)num;
    if (beat_ms < 16) beat_ms = 16;      /* sanity floor */
    if (beat_ms > 8000) beat_ms = 8000;   /* cap at the spin/roll max slice */
    ctrl_router_set_bfx_beat_ms(beat_ms);
    /* Publish the selected fraction index (0..11, 12-preset ladder) so the
     * panel / LED can derive the beat label from the SHM id, no strings. */
    int idx = s_bfx_frac_idx;
    if (idx < 0) idx = 0;
    if (idx > 11) idx = 11;
    ctrl_router_set_bfx_beat_idx(idx);
}

/* 50 Hz worker: recompute beat_ms when the panel FX-AUTO BPM changes, and
 * fire a quantize-deferred FX engage on the next local beat grid line. */
void flx6_bfx_tick(void) {
    if (!g_shm)
        return;
    if (g_shm->bfx_bpm != s_bfx_last_bpm_x10) {
        s_bfx_last_bpm_x10 = g_shm->bfx_bpm;
        bfx_publish_beat_ms();
    }
    if (s_bfx_pending && shim_now_ms() >= s_bfx_pending_at) {
        s_bfx_pending = false;
        s_bfx_engaged = true;
        bfx_set_fx_on_bit(1);
        ctrl_router_set_bfx_power(1);
        ctrl_router_set_bfx_pending(0);
        klog("[flx6_bridge] BFX quantize engage fired on beat grid\n");
    }
}

/* Quantize-aware FX engage. Turning the FX on while quantize is latched
 * defers the engage to the next local beat grid line (s_bfx_pending, fired
 * by flx6_bfx_tick); turning off is immediate. Without quantize, both
 * directions are immediate. The bridge's intent stays the source of truth
 * (s_bfx_engaged) and the local FX_SEL bit is kept consistent. */
void bfx_engage_request(int on) {
    if (!on) {
        s_bfx_pending = false;
        ctrl_router_set_bfx_pending(0);
        s_bfx_engaged = false;
        bfx_set_fx_on_bit(0);
        ctrl_router_set_bfx_power(0);
        return;
    }
    bool quantize = (g_shm && g_shm->bfx_quantize_on) ? 1 : 0;
    if (quantize) {
        /* Defer: engage on the next grid line (~1 full beat away). */
        uint32_t beat_ms = g_shm ? g_shm->bfx_beat_ms : BFX_BASE_BEAT_MS;
        if (beat_ms < 16) beat_ms = BFX_BASE_BEAT_MS;
        s_bfx_pending = true;
        s_bfx_pending_at = shim_now_ms() + beat_ms;
        ctrl_router_set_bfx_pending(1);
        return;
    }
    s_bfx_engaged = true;
    bfx_set_fx_on_bit(1);
    ctrl_router_set_bfx_power(1);
}
int rbp_beatfx_type(void) {
    return (g_frame_mixer[MIXER_OFF_FX_SEL] >> 4) & 0x0F;
}
int rbp_beatfx_channel(void) {
    uint8_t row4 = g_frame_mixer[MIXER_OFF_BTN_ROW4];
    if (row4 & MIXER_MASK_FX_CH1) return 0;
    if (row4 & MIXER_MASK_FX_CH2) return 1;
    if (row4 & MIXER_MASK_FX_CH3) return 2;
    if (row4 & MIXER_MASK_FX_CH4) return 3;
    if (row4 & MIXER_MASK_FX_CH_MST) return 4;
    return 0;
}
int hotcue_delete(int deck, int pad) {
    (void)deck; (void)pad;
    return 0;
}

/* Dispatch internal keycodes to Subucom SPI frames & SHM */
void send_rx_key(int key, int op, int sch, long val) {
    send_rx_key_fl(key, op, sch, val, 0.0f, val);
}

void send_rx_key_f(int key, int op, int sch, long val, float fval) {
    send_rx_key_fl(key, op, sch, val, fval, val);
}

void send_rx_key_fl(int key, int op, int sch, long val, float fval, long lval) {
    (void)val; (void)lval;
    bool is_press = (op == OP_PRESS || op == OP_REPEAT);
    int deck_idx = (sch >= 1 && sch <= 4) ? (sch - 1) : 0;
    int side = (deck_idx == 0 || deck_idx == 2) ? 0 : 1;
    int d_off = side * ERP_DECK2_STRIDE;
    uint8_t *deck_frame = (side == 0) ? g_frame_deck1 : g_frame_deck2;
    uint8_t bus_deck = (side == 0) ? SUBUCOM_BUS_DECK1 : SUBUCOM_BUS_DECK2;

    switch (key) {
    case K_PLAY:
        if (is_press) {
            g_play_state[deck_idx] = !g_play_state[deck_idx];
            g_frame_erp[ERP_OFF_PLAY_CUE + d_off] |= ERP_MASK_PLAY;
        } else {
            g_frame_erp[ERP_OFF_PLAY_CUE + d_off] &= ~ERP_MASK_PLAY;
        }
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_CUE:
        if (is_press) {
            g_play_state[deck_idx] = false;
            g_frame_erp[ERP_OFF_PLAY_CUE + d_off] |= ERP_MASK_CUE;
        } else {
            g_frame_erp[ERP_OFF_PLAY_CUE + d_off] &= ~ERP_MASK_CUE;
        }
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_SYNC:
        if (is_press) {
            g_frame_erp[ERP_OFF_BEAT_SYNC + d_off] |= ERP_MASK_BEAT_SYNC;
            if (g_shm) g_shm->is_sync[deck_idx] ^= 1;
        } else {
            g_frame_erp[ERP_OFF_BEAT_SYNC + d_off] &= ~ERP_MASK_BEAT_SYNC;
        }
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_MT:
        if (is_press) g_frame_erp[ERP_OFF_MASTER_TEMPO + d_off] ^= ERP_MASK_MASTER_TEMPO;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_MASTER:
        if (is_press) {
            g_frame_erp[ERP_OFF_MASTER + d_off] |= ERP_MASK_MASTER;
            if (g_shm) {
                for (int i = 0; i < 4; i++) g_shm->is_master[i] = (i == deck_idx) ? 1 : 0;
            }
        } else {
            g_frame_erp[ERP_OFF_MASTER + d_off] &= ~ERP_MASK_MASTER;
        }
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_LOOPIN:
        if (is_press) {
            g_frame_erp[ERP_OFF_LOOP_IN + d_off] |= ERP_MASK_LOOP_IN;
            led_loop_armed[deck_idx] = 1;
        } else {
            g_frame_erp[ERP_OFF_LOOP_IN + d_off] &= ~ERP_MASK_LOOP_IN;
        }
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_LOOPOUT:
        if (is_press) {
            g_frame_erp[ERP_OFF_LOOP_OUT + d_off] |= ERP_MASK_LOOP_OUT;
            led_loop_armed[deck_idx] = 0;
            if (g_shm) g_shm->is_looping[deck_idx] = 1;
        } else {
            g_frame_erp[ERP_OFF_LOOP_OUT + d_off] &= ~ERP_MASK_LOOP_OUT;
        }
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_RELOOP:
        if (is_press) {
            g_frame_erp[ERP_OFF_RELOOP + d_off] |= ERP_MASK_RELOOP;
            led_loop_armed[deck_idx] = 0;
            if (g_shm) g_shm->is_looping[deck_idx] ^= 1;
        } else {
            g_frame_erp[ERP_OFF_RELOOP + d_off] &= ~ERP_MASK_RELOOP;
        }
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_CALL_PREV:
        if (is_press) g_frame_erp[ERP_OFF_CALL_PREV + d_off] |= ERP_MASK_CALL_PREV;
        else          g_frame_erp[ERP_OFF_CALL_PREV + d_off] &= ~ERP_MASK_CALL_PREV;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_CALL_NEXT:
        if (is_press) g_frame_erp[ERP_OFF_CALL_NEXT + d_off] |= ERP_MASK_CALL_NEXT;
        else          g_frame_erp[ERP_OFF_CALL_NEXT + d_off] &= ~ERP_MASK_CALL_NEXT;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_MEM_CUE:
        if (is_press) g_frame_erp[ERP_OFF_CALL_PREV + d_off] |= ERP_MASK_CALL_PREV;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_MEM_DEL:
        if (is_press) g_frame_erp[ERP_OFF_DELETE + d_off] |= ERP_MASK_DELETE;
        else          g_frame_erp[ERP_OFF_DELETE + d_off] &= ~ERP_MASK_DELETE;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_HOTCUE:
        if (is_press) g_frame_erp[ERP_OFF_PADMODE + d_off] = ERP_MASK_HOTCUE;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_ALOOP:
        if (is_press) g_frame_erp[ERP_OFF_PADMODE + d_off] = ERP_MASK_BEATLOOP;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_SLIPLOOP:
        if (is_press) g_frame_erp[ERP_OFF_PADMODE + d_off] = ERP_MASK_SLIPLOOP;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_BEATJUMP:
        if (is_press) g_frame_erp[ERP_OFF_PADMODE + d_off] = ERP_MASK_BEATJUMP;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_SELECTOR:
        if (op == OP_ROTATE) {
            int delta = (val < 0) ? -1 : 1;
            g_browse_ctr = (uint8_t)(g_browse_ctr + delta);
            g_frame_mixer[MIXER_OFF_KNOB_CTR] = g_browse_ctr;
        } else {
            g_frame_mixer[MIXER_OFF_KNOB_PUSH] = is_press ? MIXER_MASK_KNOB_PUSH : 0x00;
            g_frame_mixer[MIXER_OFF_LATCH] = is_press ? MIXER_LATCH_PRESSED : MIXER_LATCH_IDLE;
        }
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;

    case K_BACK:
        if (is_press) g_frame_mixer[MIXER_OFF_CORNERS] |= PANEL_MASK_BACK;
        else          g_frame_mixer[MIXER_OFF_CORNERS] &= ~PANEL_MASK_BACK;
        g_frame_mixer[MIXER_OFF_LATCH] = is_press ? MIXER_LATCH_PRESSED : MIXER_LATCH_IDLE;
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;

    case K_BROWSE:
        if (is_press) g_frame_mixer[MIXER_OFF_TABS] |= PANEL_MASK_BROWSE;
        else          g_frame_mixer[MIXER_OFF_TABS] &= ~PANEL_MASK_BROWSE;
        g_frame_mixer[MIXER_OFF_LATCH] = is_press ? MIXER_LATCH_PRESSED : MIXER_LATCH_IDLE;
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;

    case K_SOURCE:
        if (is_press) g_frame_mixer[MIXER_OFF_TABS] |= PANEL_MASK_SOURCE;
        else          g_frame_mixer[MIXER_OFF_TABS] &= ~PANEL_MASK_SOURCE;
        g_frame_mixer[MIXER_OFF_LATCH] = is_press ? MIXER_LATCH_PRESSED : MIXER_LATCH_IDLE;
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;

    case K_LOAD: {
        uint8_t load_masks[4] = { PANEL_MASK_LOAD1, PANEL_MASK_LOAD2, PANEL_MASK_LOAD3, PANEL_MASK_LOAD4 };
        if (deck_idx >= 0 && deck_idx < 4) {
            if (is_press) {
                g_frame_mixer[MIXER_OFF_CORNERS] |= load_masks[deck_idx];
                g_track_loaded[deck_idx] = true;
            } else {
                g_frame_mixer[MIXER_OFF_CORNERS] &= ~load_masks[deck_idx];
            }
            g_frame_mixer[MIXER_OFF_LATCH] = is_press ? MIXER_LATCH_PRESSED : MIXER_LATCH_IDLE;
            send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        }
        break;
    }

    case K_SHORTCUT:
        if (is_press) g_frame_mixer[MIXER_OFF_CORNERS] |= PANEL_MASK_SHORTCUT;
        else          g_frame_mixer[MIXER_OFF_CORNERS] &= ~PANEL_MASK_SHORTCUT;
        g_frame_mixer[MIXER_OFF_LATCH] = is_press ? MIXER_LATCH_PRESSED : MIXER_LATCH_IDLE;
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;

    case K_MENU:
        if (is_press) g_frame_mixer[MIXER_OFF_TABS] |= PANEL_MASK_MENU;
        else          g_frame_mixer[MIXER_OFF_TABS] &= ~PANEL_MASK_MENU;
        g_frame_mixer[MIXER_OFF_LATCH] = is_press ? MIXER_LATCH_PRESSED : MIXER_LATCH_IDLE;
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;

    case K_FILTER:
    case K_DUBECHO:
    case K_NOISE:
    case K_SPACE:
    case K_CRUSH:
    case K_SWEEP: {
        /* Sound Color FX, bank model (see cfx_bank.h, type = bank*4+slot):
         *   K_FILTER  -> slot 1 of the active bank
         *   K_DUBECHO -> slot 2
         *   K_NOISE   -> slot 3
         *   K_SWEEP   -> next bank (wraps 3 -> 0)
         *   K_SPACE   -> previous bank (wraps 0 -> 3)
         *   K_CRUSH   -> FX off (type 0)
         * Bank 0: Sweep/Space/Noise . Bank 1: Crush/Jet/GComp
         * Bank 2: Trem/Zip/CSweep    . Bank 3: Vowel/Pitch/FEcho */
        unsigned slot = 1;
        uint8_t mask = MIXER_MASK_SCFX_FILTER;
        int bank_step = 0;
        if (key == K_FILTER)       { slot = 1; mask = MIXER_MASK_SCFX_FILTER; }
        else if (key == K_DUBECHO) { slot = 2; mask = MIXER_MASK_SCFX_DUBECHO; }
        else if (key == K_NOISE)   { slot = 3; mask = MIXER_MASK_SCFX_NOISE; }
        else if (key == K_SWEEP)   { bank_step = +1; }
        else if (key == K_SPACE)   { bank_step = -1; }

        if (bank_step) {
            s_cfx_bank = ((s_cfx_bank + bank_step) % 4 + 4) % 4;
            cfx_publish(0); /* new bank starts clean (FX off) */
            g_frame_mixer[MIXER_OFF_BTN_ROW2] &= ~(MIXER_MASK_SCFX_SPACE | MIXER_MASK_SCFX_DUBECHO |
                                                   MIXER_MASK_SCFX_CRUSH | MIXER_MASK_SCFX_SWEEP |
                                                   MIXER_MASK_SCFX_NOISE | MIXER_MASK_SCFX_FILTER);
            g_frame_mixer[MIXER_OFF_BTN_ROW2] |= (bank_step > 0) ? MIXER_MASK_SCFX_SWEEP
                                                                 : MIXER_MASK_SCFX_SPACE;
            send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
            break;
        }

        unsigned type = (key == K_CRUSH) ? 0u : cfx_slot_type(slot);
        cfx_publish(type);

        g_frame_mixer[MIXER_OFF_BTN_ROW2] &= ~(MIXER_MASK_SCFX_SPACE | MIXER_MASK_SCFX_DUBECHO |
                                               MIXER_MASK_SCFX_CRUSH | MIXER_MASK_SCFX_SWEEP |
                                               MIXER_MASK_SCFX_NOISE | MIXER_MASK_SCFX_FILTER);
        g_frame_mixer[MIXER_OFF_BTN_ROW2] |= mask;
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;
    }

    case K_COLOR: {
        int c = (sch >= 1 && sch <= 4) ? (sch - 1) : 0;
        uint16_t val10 = (uint16_t)(fval * 1023.0f);
        if (c == 0)      local_set10(g_frame_mixer, MX_REG_CH1_COLOR, val10);
        else if (c == 1) local_set10(g_frame_mixer, MX_REG_CH2_COLOR, val10);
        else if (c == 2) local_set10(g_frame_mixer, MX_REG_CH3_COLOR, val10);
        else if (c == 3) local_set10(g_frame_mixer, MX_REG_CH4_COLOR, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        ctrl_router_set_cfx_color(c, fval);
        break;
    }

    case K_TRIM: {
        int c = (sch >= 1 && sch <= 4) ? (sch - 1) : 0;
        uint16_t val10 = (uint16_t)(fval * 1023.0f);
        if (c == 0)      local_set10(g_frame_mixer, MX_REG_CH1_TRIM, val10);
        else if (c == 1) local_set10(g_frame_mixer, MX_REG_CH2_TRIM, val10);
        else if (c == 2) local_set10(g_frame_mixer, MX_REG_CH3_TRIM, val10);
        else if (c == 3) local_set10(g_frame_mixer, MX_REG_CH4_TRIM, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;
    }

    case K_EQH: {
        int c = (sch >= 1 && sch <= 4) ? (sch - 1) : 0;
        uint16_t val10 = (uint16_t)(fval * 1023.0f);
        if (c == 0)      local_set10(g_frame_mixer, MX_REG_CH1_HI, val10);
        else if (c == 1) local_set10(g_frame_mixer, MX_REG_CH2_HI, val10);
        else if (c == 2) local_set10(g_frame_mixer, MX_REG_CH3_HI, val10);
        else if (c == 3) local_set10(g_frame_mixer, MX_REG_CH4_HI, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        ctrl_router_set_eq(c, 0, fval);
        break;
    }

    case K_EQM: {
        int c = (sch >= 1 && sch <= 4) ? (sch - 1) : 0;
        uint16_t val10 = (uint16_t)(fval * 1023.0f);
        if (c == 0)      local_set10(g_frame_mixer, MX_REG_CH1_MID, val10);
        else if (c == 1) local_set10(g_frame_mixer, MX_REG_CH2_MID, val10);
        else if (c == 2) local_set10(g_frame_mixer, MX_REG_CH3_MID, val10);
        else if (c == 3) local_set10(g_frame_mixer, MX_REG_CH4_MID, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        ctrl_router_set_eq(c, 1, fval);
        break;
    }

    case K_EQL: {
        int c = (sch >= 1 && sch <= 4) ? (sch - 1) : 0;
        uint16_t val10 = (uint16_t)(fval * 1023.0f);
        if (c == 0)      local_set10(g_frame_mixer, MX_REG_CH1_LOW, val10);
        else if (c == 1) local_set10(g_frame_mixer, MX_REG_CH2_LOW, val10);
        else if (c == 2) local_set10(g_frame_mixer, MX_REG_CH3_LOW, val10);
        else if (c == 3) local_set10(g_frame_mixer, MX_REG_CH4_LOW, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        ctrl_router_set_eq(c, 2, fval);
        break;
    }

    case K_FADER:
        me_set_channel_fader(deck_idx, fval);
        break;

    case K_XFADER:
        me_set_crossfader(fval);
        break;

    case K_HPMIX: {
        uint16_t val10 = (uint16_t)(fval * 1023.0f);
        local_set10(g_frame_mixer, MX_REG_HP_MIX, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        ctrl_router_set_cue_master_mix(fval);
        break;
    }

    case K_HPLEVEL: {
        uint16_t val10 = (uint16_t)(fval * 1023.0f);
        local_set10(g_frame_mixer, MX_REG_HP_LEVEL, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        ctrl_router_set_headphones_gain(fval);
        break;
    }

    case K_MASTERLVL: {
        uint16_t val10 = (uint16_t)(fval * 1023.0f);
        local_set10(g_frame_mixer, MX_REG_MASTER_LEVEL, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        ctrl_router_set_master_gain(fval);
        break;
    }

    case K_VINYL:
        if (is_press) g_frame_erp[ERP_OFF_JOG_MODE + d_off] |= ERP_MASK_JOG_MODE;
        else          g_frame_erp[ERP_OFF_JOG_MODE + d_off] &= ~ERP_MASK_JOG_MODE;
        send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        break;

    case K_JOG_TOUCH: {
        /* Mirror the active-deck remap used by the rotation path (flx6_jog):
         * ch 0 -> active_left_deck, ch 1 -> active_right_deck. Without this,
         * after a deck toggle the touch state is tracked on the wrong deck
         * and "feels detached" while the platter is actually spinning. */
        int jog_deck = deck_idx;
        if (jog_deck == 0) jog_deck = active_left_deck;
        else if (jog_deck == 1) jog_deck = active_right_deck;
        s_jog_touched[jog_deck] = is_press;
        /* Press: finger on platter -> forward-touch indicator.
         * Release: finger off -> plain release. Either way keep the last
         * platter period (momentum): the platter coasts to a stop via the
         * idle handler / next rotation event, like a real DJ releasing the
         * record, rather than snapping to STOPPED here. */
        deck_frame[9] = is_press ? JOG_TOUCH_FWD : JOG_TOUCH_RELEASE;
        deck_frame[12] = (uint8_t)(s_last_period[jog_deck] & 0xFF);
        deck_frame[13] = (uint8_t)((s_last_period[jog_deck] >> 8) & 0xFF);
        send_bus_frame(bus_deck, deck_frame);
        break;
    }

    case K_JOG_ROT: {
        int jog_deck = deck_idx;
        if (jog_deck == 0) jog_deck = active_left_deck;
        else if (jog_deck == 1) jog_deck = active_right_deck;
        uint16_t pos = (uint16_t)(lval & 0xFFFF);
        float speed = fabsf(fval);
        int32_t raw_period;
        if (speed > 0.001f) {
            raw_period = (int32_t)round(1.8f / (speed * 720.0f) * 1000000.0f);
            if (raw_period < 1) raw_period = 1;
            if (raw_period > 65534) raw_period = 65534;
            s_last_period[jog_deck] = (uint16_t)raw_period;
        } else {
            /* Finger held on the platter (touch bit set) -> keep the last
             * platter speed ("pinch the record"). No touch and no motion ->
             * the idle handler stopped the platter: snap to STOPPED. */
            raw_period = s_jog_touched[jog_deck] ? s_last_period[jog_deck] : JOG_STOPPED;
        }
        uint16_t period = (uint16_t)raw_period;
        deck_frame[10] = (uint8_t)(pos & 0xFF);
        deck_frame[11] = (uint8_t)((pos >> 8) & 0xFF);
        deck_frame[12] = (uint8_t)(period & 0xFF);
        deck_frame[13] = (uint8_t)((period >> 8) & 0xFF);

        if (s_jog_touched[jog_deck]) {
            if (speed <= 0.001f) {
                deck_frame[9] = JOG_TOUCH_FWD;
            } else {
                deck_frame[9] = (fval >= 0.0f) ? JOG_TOUCH_FWD : JOG_TOUCH_BACK;
            }
        } else {
            if (speed <= 0.001f) {
                deck_frame[9] = JOG_TOUCH_RELEASE;
            } else {
                deck_frame[9] = (fval >= 0.0f) ? 0x04 : 0x00;
            }
        }
        send_bus_frame(bus_deck, deck_frame);
        break;
    }

    case K_TEMPO_SLIDER: {
        /* norm: -1.0 .. +1.0 -> Subucom position 12..1012 */
        uint16_t pos = (uint16_t)(512 + (fval * 500.0f));
        subucom_set_deck_tempo(deck_frame, pos);
        send_bus_frame(bus_deck, deck_frame);
        break;
    }

    case K_BFX:
        /* Merge-FX push (momentary): toggle the active FX engage state. */
        if (is_press) bfx_engage_request(!s_bfx_engaged);
        break;

    case K_BFXSET:
        /* Latch the active FX to on/off (val 0/1) — used by the FLX6 slot
         * engage buttons, which previously sent K_BFX press+release and
         * cancelled themselves (net off -> the effect would not switch on). */
        bfx_engage_request(val != 0);
        break;

    case K_BFXTYPE: {
        uint8_t type_nibble = ((uint8_t)val & 0x0F) << 4;
        g_frame_mixer[MIXER_OFF_FX_SEL] = (g_frame_mixer[MIXER_OFF_FX_SEL] & 0x0F) | type_nibble;
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        /* Map the rbp-native FX-switch position to the DJM A9 Beat-FX
         * registry (bfx_type) the software engine applies, via the shared
         * table (bfx_native_map.h) so it matches the glass picker. Six
         * slots: Echo(1) Reverb(5) Spiral(3) Transient(10) Roll(11)
         * Flanger(6); Backspin/RevRoll are host-only extras, unreachable.
         * 1-FX-global radio: the last-touched slot owns the global effect;
         * the rack it belongs to becomes bfx_active_rack (0 = native
         * positions 1/3/5, 1 = 6/10/11) so the panel follows the right rack. */
        ctrl_router_set_bfx_type((unsigned)flx6_bfx_to_registry(val));
        /* 1-FX-global radio: the rack owning the last-touched slot takes the
         * display focus (bfx_active_rack). Native positions: R1 = Echo(1)/
         * Reverb(5)/Spiral(3) < 6, R2 = Transient(10)/Roll(11)/Flanger(6)
         * >= 6, so val >= 6 cleanly selects rack 2; the other rack's slots
         * stay dark. */
        s_bfx_active_rack = (val >= 6) ? 1 : 0;
        ctrl_router_set_bfx_active_rack(s_bfx_active_rack);
        /* Repaint the EP147 on-screen Beat FX panel: the emu API takes the
         * native switch position; the fraction preset follows so the panel
         * TIME / X-PAD slot also track the daemon's beat step. */
        bfx_fwd_emu(1, (uint8_t)val);
        bfx_fwd_emu(8, bfx_frac_to_preset(s_bfx_frac_idx));
        break;
    }

    case K_BFXCH: {
        int ch_idx = (int)val;
        g_frame_mixer[MIXER_OFF_BTN_ROW4] &= ~(MIXER_MASK_FX_CH1 | MIXER_MASK_FX_CH2 |
                                              MIXER_MASK_FX_CH3 | MIXER_MASK_FX_CH4 |
                                              MIXER_MASK_FX_CH_MST | MIXER_MASK_FX_CH_MIC);
        if (ch_idx == 0) g_frame_mixer[MIXER_OFF_BTN_ROW4] |= MIXER_MASK_FX_CH1;
        else if (ch_idx == 1) g_frame_mixer[MIXER_OFF_BTN_ROW4] |= MIXER_MASK_FX_CH2;
        else if (ch_idx == 2) g_frame_mixer[MIXER_OFF_BTN_ROW4] |= MIXER_MASK_FX_CH3;
        else if (ch_idx == 3) g_frame_mixer[MIXER_OFF_BTN_ROW4] |= MIXER_MASK_FX_CH4;
        else if (ch_idx >= 4) g_frame_mixer[MIXER_OFF_BTN_ROW4] |= MIXER_MASK_FX_CH_MST;
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        /* Publish the channel insert to SHM (0..3 = strip, >=4 = MASTER). The
         * audio engine still applies master-only until Phase 2 routing; this
         * stores the choice so Phase 2 routes the FX into the right strip. */
        ctrl_router_set_bfx_channel((ch_idx < 4) ? ch_idx : 4);
        break;
    }

    case K_TIME: {
        int delta = (int)val;
        uint16_t cur = (uint16_t)(g_frame_mixer[MIXER_OFF_FX_TIME_LO] | (g_frame_mixer[MIXER_OFF_FX_TIME_HI] << 8));
        cur = (uint16_t)(cur + delta);
        g_frame_mixer[MIXER_OFF_FX_TIME_LO] = (uint8_t)(cur & 0xFF);
        g_frame_mixer[MIXER_OFF_FX_TIME_HI] = (uint8_t)((cur >> 8) & 0xFF);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;
    }

    case K_DEPTH: {
        /* Normalize the raw CC to 0..1, then apply the square (exponential)
         * depth curve so the top half of the knob sweep is the useful
         * range. The control path publishes the raw target to SHM; the
         * audio thread (Phase 2 bfx_route) applies a one-pole low-pass
         * for zipper-free smoothing — no LP here (event-driven MIDI
         * intervals would stall or snap the value). */
        float x = fval;
        if (x < 0.0f) x = 0.0f;
        if (x > 1.0f) x = 1.0f;
        float target = x * x;
        uint16_t val10 = (uint16_t)(target * 1023.0f);
        local_set10(g_frame_mixer, MX_REG_BFX_DEPTH, val10);
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        ctrl_router_set_bfx_depth(target);
        break;
    }

    case K_BEATPREV:
        if (is_press && s_bfx_frac_idx > 0) {
            s_bfx_frac_idx--;
            bfx_publish_beat_ms();
            /* SINGLE division driver: repaint the panel (byte 86) from the
             * daemon's 12-preset ladder. We deliberately do NOT fire the
             * BEAT_REV latch here -- a latch press makes the EP147 app step
             * its OWN division counter while this byte-86 write steps the
             * display; two drivers on one panel = the division jumps
             * (1/2->1, 4->16). Byte 86 is the only driver now. */
            bfx_fwd_emu(8, bfx_frac_to_preset(s_bfx_frac_idx));
        }
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;

    case K_BEATNEXT:
        if (is_press && s_bfx_frac_idx < 11) {
            s_bfx_frac_idx++;
            bfx_publish_beat_ms();
            bfx_fwd_emu(8, bfx_frac_to_preset(s_bfx_frac_idx));
        }
        send_bus_frame(SUBUCOM_BUS_MIXER, g_frame_mixer);
        break;

    default:
        /* Performance Pads 1..8 */
        if (key >= K_PAD1 && key <= (K_PAD1 + 7)) {
            uint8_t p = (uint8_t)(key - K_PAD1);
            if (is_press) g_frame_erp[ERP_OFF_PADS + d_off] |= (1 << p);
            else          g_frame_erp[ERP_OFF_PADS + d_off] &= ~(1 << p);
            send_bus_frame(SUBUCOM_BUS_ERP, g_frame_erp);
        }
        break;
    }
}

