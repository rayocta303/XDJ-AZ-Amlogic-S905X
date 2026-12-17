#!/usr/bin/env python3
# shm_snap.py -- live snapshot / analyzer for /dev/shm/xdj_az_shared
# Read-only. Decodes the BFX + CFX telemetry blocks so corrections can be
# verified on the target without a debugger. Run on the Armbian board:
#     python3 shm_snap.py [N]      # N optional: repeat N times, 0.5 s apart
#
# Offsets mirror src/shims/xdj_az_shm.h (pragma pack(1), 862 B total).
import struct, sys, time, fcntl

PATH = "/dev/shm/xdj_az_shared"
SIZE = 862

# --- field offsets (computed from xdj_az_shm.h, pack(1)) -------------------
# We decode only the fields that matter for the FX corrections; offsets are
# absolute byte positions. Recomputed from the struct layout; keep in sync.
OFF_BFX_TYPE    = 790   # u8  0..10 registry
OFF_BEAT_EXTRA  = 791   # u8
OFF_BFX_POWER   = 792   # u8
OFF_BFX_DEPTH   = 793   # f32
OFF_BFX_BEAT_MS = 797   # u32
OFF_DSP_SEQ     = 801   # u32
OFF_BFX_BPM     = 853   # u16
OFF_BFX_DELTA   = 855   # u16
OFF_BFX_CHANNEL = 857   # u8
OFF_BFX_QUANT   = 858   # u8
OFF_BFX_PEND    = 859   # u8
OFF_BFX_BEATIDX = 860   # u8
OFF_BFX_RACK    = 861   # u8

BFXNAMES = ["Off","Echo","Delay","Reverb","Flanger","Transient","Pitch",
            "Spiral","Roll","Backspin","RevRoll"]
# 12-preset ladder, matches flx6_bridge s_bfx_fractions + touch_shim s_bfx_presets
FRACTIONS = [(1,16),(1,8),(1,4),(1,3),(1,2),(2,3),(3,4),(1,1),(2,1),(4,1),(8,1),(16,1)]

def read_shm():
    with open(PATH, "rb") as f:
        data = f.read(SIZE)
    return data

def u8(d,o):   return d[o]
def u16(d,o):  return struct.unpack_from("<H", d, o)[0]
def u32(d,o):  return struct.unpack_from("<I", d, o)[0]
def f32(d,o):  return struct.unpack_from("<f", d, o)[0]

def main():
    reps = int(sys.argv[1]) if len(sys.argv) > 1 else 1
    for i in range(reps):
        if i:
            time.sleep(0.5)
        d = read_shm()
        if len(d) < SIZE:
            print("short read (%d)" % len(d)); return 1
        magic, ver = struct.unpack_from("<I", d, 0)[0], u32(d, 4)
        btype = u8(d, OFF_BFX_TYPE)
        power = u8(d, OFF_BFX_POWER)
        depth = f32(d, OFF_BFX_DEPTH)
        bms   = u32(d, OFF_BFX_BEAT_MS)
        seq   = u32(d, OFF_DSP_SEQ)
        bpm   = u16(d, OFF_BFX_BPM)
        delta = u16(d, OFF_BFX_DELTA)
        chan  = u8(d, OFF_BFX_CHANNEL)
        quant = u8(d, OFF_BFX_QUANT)
        pend  = u8(d, OFF_BFX_PEND)
        bidx  = u8(d, OFF_BFX_BEATIDX)
        rack  = u8(d, OFF_BFX_RACK)

        frac = FRACTIONS[bidx] if 0 <= bidx < len(FRACTIONS) else (0,0)
        bname = BFXNAMES[btype] if btype < len(BFXNAMES) else "?%d" % btype
        channame = {0:"CH1",1:"CH2",2:"CH3",3:"CH4",4:"MASTER"}.get(chan, str(chan))

        # expected beat_ms given fraction + bpm (bpm 0 -> 120 fallback)
        eff_bpm = bpm / 10.0 if bpm else 120.0
        full_ms = 60000.0 / eff_bpm if eff_bpm else 500.0
        exp_ms = int(full_ms * frac[0] / frac[1]) if frac[1] else 0
        ok = "OK" if (abs(exp_ms - bms) <= 1) else "MISMATCH(expect %d)" % exp_ms

        print("=== shm snap %d ===" % i)
        print("  magic=0x%08x ver=%d seq=%d" % (magic, ver, seq))
        print("  BFX   : type=%s power=%d depth=%.3f chan=%s rack=%d quant=%d pending=%d"
              % (bname, power, depth, channame, rack, quant, pend))
        print("  BEAT  : idx=%d (%d/%d) beat_ms=%d ms (%s)  bpm_x10=%d (%.1f)"
              % (bidx, frac[0], frac[1], bms, ok, bpm, eff_bpm))
        print("  ENGINE: bfx_delta=%d (0=idle/bypass)" % delta)
    return 0

if __name__ == "__main__":
    sys.exit(main())
