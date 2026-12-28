#!/usr/bin/env python3
"""dsp_probe.py -- Live XDJ-AZ DSP SHM probe & injector.

Two jobs:
  * read  : decode the full packed SHM layout (control + telemetry fields).
  * sweep : write a matrix of DSP control states into the SHM exactly the way
            the control thread (ctrl_router) does -- set the fields, then
            bump dsp_seq ONCE so the audio thread snapshots a consistent set
            -- and after each step verify the running EP147 process did not
            crash (pid stable + service active).

The SHM struct (xdj_az_shm.h) is #pragma pack(1); total size 866 bytes.
Offsets below mirror the header field order exactly.

Run as root on the S905X target:
  python3 dsp_probe.py read
  python3 dsp_probe.py sweep [--only cfx|eq|bfx] [--settle-ms 300]
"""
import mmap
import os
import struct
import subprocess
import sys
import time

PATH = "/dev/shm/xdj_az_shared"

# ---- packed(1) offsets, mirroring xdj_az_shm.h field order -------------
OFF = {
    "magic": 0, "version": 4, "seq": 8,
    "vu_channel": 12,        # 4 u8
    "vu_master_l": 16, "vu_master_r": 17, "vu_cue_l": 18, "vu_cue_r": 19,
    "track_loaded": 20,      # 4 u8
    "mosi_size": 24,         # 4 u32
    "mosi_buf": 40,          # 4 x 152 u8
    "mosi_count": 648,       # 4 u32
    "channel_gain": 664,     # 4 f32
    "cross_assign": 680,     # 4 i8
    "cross_position": 684,   # f32
    "master_gain": 688,      # f32
    "headphones_gain": 692,  # f32
    "cue_master_mix": 696,   # f32
    "cue_mask": 700,         # u8
    "eq_high": 701,          # 4 f32
    "eq_mid": 717,           # 4 f32
    "eq_low": 733,           # 4 f32
    "eq_mode": 749,          # 4 u8  (0=EQ,1=Isolator)
    "cfx_bank": 753,         # u8 (retired, always 0)
    "cfx_type": 754,         # 4 u8
    "cfx_color": 758,        # 4 f32
    "cfx_param": 774,        # 4 f32
    "bfx_type": 790,         # u8
    "beat_extra_mode": 791,  # u8
    "bfx_power": 792,        # u8
    "bfx_depth": 793,        # f32
    "bfx_beat_ms": 797,      # u32
    "dsp_seq": 801,          # u32  <-- audio-thread trigger
    "playhead_pos": 805,    # 4 i64
    "is_playing": 837,       # 4 u8
    "is_sync": 841,         # 4 u8
    "is_master": 845,       # 4 u8
    "is_looping": 849,      # 4 u8
    "bfx_bpm": 853,         # u16
    "bfx_delta": 855,       # u16  (audio-thread written: FX actually running)
    "bfx_channel": 857,     # u8
    "bfx_quantize_on": 858,  # u8
    "bfx_pending_on": 859,   # u8
    "bfx_beat_idx": 860,     # u8
    "bfx_active_rack": 861,  # u8
    "xfader_curve": 862,     # i32 (0=SHARP,1=MID,2=MID_HALF)
}
TOTAL = 866

CFX = ["OFF", "FILTER", "SWEEP", "NOISE", "CRUSH", "DUBECHO", "SPACE", "GCOMP"]
BFX = ["OFF", "ECHO", "DELAY", "REVERB", "FLANGER", "TRANSIENT", "PITCH",
       "SPIRAL", "ROLL", "BACKSPIN", "REVROLL", "PING_PONG", "HELIX",
       "PHASER", "FILTER", "TRIP_FILTER", "TRIP_ROLL", "MOBIUS"]


def ep_main_pid():
    """The single main EP147 process, matched by exact comm (not cmdline,
    which also matches unrelated coprocesses that fork/re-exec quickly)."""
    try:
        out = subprocess.check_output(
            "pgrep -x EP147", shell=True).split()
        return out[0].decode() if out else None
    except subprocess.CalledProcessError:
        return None


def service_active():
    try:
        r = subprocess.check_output(
            "systemctl is-active xdjaz", shell=True).decode().strip()
        return r == "active"
    except subprocess.CalledProcessError:
        return False


def read_all():
    with open(PATH, "rb") as f:
        b = f.read()
    if len(b) < TOTAL:
        print("SHM too small: %d" % len(b))
        return None
    d = {}
    d["seq"] = struct.unpack_from("<I", b, OFF["seq"])[0]
    d["dsp_seq"] = struct.unpack_from("<I", b, OFF["dsp_seq"])[0]
    d["vu_master_l"] = b[OFF["vu_master_l"]]
    d["vu_master_r"] = b[OFF["vu_master_r"]]
    d["track_loaded"] = list(b[OFF["track_loaded"]:OFF["track_loaded"] + 4])
    d["is_playing"] = list(b[OFF["is_playing"]:OFF["is_playing"] + 4])
    d["cfx_type"] = list(b[OFF["cfx_type"]:OFF["cfx_type"] + 4])
    d["cfx_color"] = struct.unpack_from("<4f", b, OFF["cfx_color"])
    d["eq_mode"] = list(b[OFF["eq_mode"]:OFF["eq_mode"] + 4])
    d["bfx_type"] = b[OFF["bfx_type"]]
    d["bfx_power"] = b[OFF["bfx_power"]]
    d["bfx_depth"] = struct.unpack_from("<f", b, OFF["bfx_depth"])[0]
    d["bfx_delta"] = struct.unpack_from("<H", b, OFF["bfx_delta"])[0]
    return d


def print_state(d, label=""):
    print("%s cfx=%s color=[%.2f %.2f %.2f %.2f] eq_mode=%s "
          "bfx=%s(%s) pwr=%d depth=%.2f delta=%d | seq=%d dsp_seq=%d "
          "vuM=%d/%d playing=%s" % (
              label,
              [CFX[t] if t < len(CFX) else "?" for t in d["cfx_type"]],
              *d["cfx_color"],
              d["eq_mode"],
              BFX[d["bfx_type"]] if d["bfx_type"] < len(BFX) else "?",
              d["bfx_type"],
              d["bfx_power"], d["bfx_depth"], d["bfx_delta"],
              d["seq"], d["dsp_seq"],
              d["vu_master_l"], d["vu_master_r"], d["is_playing"]))


class Shm:
    def __init__(self):
        self.fd = os.open(PATH, os.O_RDWR)
        self.mm = mmap.mmap(self.fd, TOTAL)

    def set_fields(self, writes):
        """writes: dict name->bytes value; bumps dsp_seq once."""
        for name, val in writes.items():
            self.mm[OFF[name]:OFF[name] + len(val)] = val
        seq = struct.unpack_from("<I", self.mm, OFF["dsp_seq"])[0] + 1
        struct.pack_into("<I", self.mm, OFF["dsp_seq"], seq)

    def close(self):
        self.mm.close()
        os.close(self.fd)


def cfx_writes(t, color, ch=0):
    # set channel ch only; others stay as-is (we set all 4 in sweep for clarity)
    return None  # handled inline


def sweep(only, settle_ms):
    shm = Shm()
    main0 = ep_main_pid()
    print("EP147 main pid: %s, service=%s" %
          (main0, "active" if service_active() else "NOT-ACTIVE"))
    base = read_all()
    print_state(base, "BASE   ")
    crashes = []
    nsteps = [0]

    def step(tag, writes, check_delta=None):
        nsteps[0] += 1
        shm.set_fields(writes)
        time.sleep(settle_ms / 1000.0)
        d = read_all()
        main1 = ep_main_pid()
        crashed = (main0 is None) or (main1 != main0) or not service_active()
        print_state(d, tag + " ")
        if crashed:
            print("  !! CRASH detected after %s (main was %s now %s, service=%s)"
                  % (tag, main0, main1,
                     "active" if service_active() else "inactive"))
            crashes.append(tag)
        if check_delta:
            print("  bfx_delta=%d (expect>0)" % d["bfx_delta"])

    # all-4-channel helper builders
    def cfx_all(t, color):
        return {"cfx_type": struct.pack("<4B", t, t, t, t),
                "cfx_color": struct.pack("<4f", color, color, color, color),
                "cfx_param": struct.pack("<4f", 0.5, 0.5, 0.5, 0.5)}

    def eq_all(mode, h, m, l):
        return {"eq_mode": struct.pack("<4B", mode, mode, mode, mode),
                "eq_high": struct.pack("<4f", h, h, h, h),
                "eq_mid": struct.pack("<4f", m, m, m, m),
                "eq_low": struct.pack("<4f", l, l, l, l)}

    # 1) reset to a known neutral baseline
    step("RESET",
         {**cfx_all(0, 0.5), **eq_all(0, 0.5, 0.5, 0.5),
          "bfx_type": struct.pack("<B", 0),
          "bfx_power": struct.pack("<B", 0),
          "bfx_depth": struct.pack("<f", 1.0)})

    if only in ("all", "cfx"):
        # 2) CFX OFF + each neutral (0.5) = mandatory exact bypass
        step("CFX_OFF", cfx_all(0, 0.5))
        for t in range(1, 8):
            step("CFX_%s_neutral" % CFX[t], cfx_all(t, 0.5))
        # 3) each CFX active (color away from 0.5) -- must not crash
        for t in range(1, 8):
            step("CFX_%s_active" % CFX[t], cfx_all(t, 1.0))
        step("CFX_BACKOFF", cfx_all(0, 0.5))

    if only in ("all", "eq"):
        # 4) normal EQ extremes
        step("EQ_lowcut", eq_all(0, 0.5, 0.5, 0.0))
        step("EQ_highboost", eq_all(0, 1.0, 0.5, 0.5))
        step("EQ_flat", eq_all(0, 0.5, 0.5, 0.5))
        # 5) isolator: full kill, then band separation, then restore
        step("ISO_kill", eq_all(1, 0.0, 0.0, 0.0))
        step("ISO_mid", eq_all(1, 0.5, 0.5, 0.0))
        step("ISO_flat", eq_all(1, 1.0, 0.5, 0.5))
        step("EQ_restore", eq_all(0, 0.5, 0.5, 0.5))

    if only in ("all", "bfx"):
        # 6) power BFX on, sweep every registry id at full depth
        step("BFX_on", dict(bfx_type=struct.pack("<B", 1),
                            bfx_power=struct.pack("<B", 1),
                            bfx_depth=struct.pack("<f", 1.0)))
        for t in range(1, len(BFX)):
            step("BFX_%s" % BFX[t],
                 dict(bfx_type=struct.pack("<B", t)))
        step("BFX_off", dict(bfx_type=struct.pack("<B", 0),
                             bfx_power=struct.pack("<B", 0)))

    shm.close()
    if crashes:
        print("SWEEP FAILED -- crash at: %s" % ", ".join(crashes))
        return 1
    print("SWEEP OK -- no crash across %d steps (EP147 pid stable, service active)"
          % nsteps[0])
    return 0


def main():
    argv = sys.argv[1:]
    if not argv or argv[0] == "read":
        d = read_all()
        if d:
            print_state(d, "NOW   ")
        return 0
    if argv[0] == "sweep":
        only = "all"
        settle = 300
        i = 1
        while i < len(argv):
            if argv[i] == "--only":
                i += 1
                if i < len(argv):
                    only = argv[i]
            elif argv[i] == "--settle-ms":
                i += 1
                if i < len(argv):
                    settle = int(argv[i])
            i += 1
        return sweep(only, settle)
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
