# AGENT.md — mental model & peta arsitektur XDJ-AZ (EP147) untuk AI Agent

Dokumen ini untuk **agent AI** (dan developer manusia) yang akan memodifikasi
repo. `CLAUDE.md` = cheat-sheet operasional; dokumen ini = **gambaran besar**:
apa yang berjalan, mengapa, dan bagaimana setiap bagian saling terkait.

## 1. Big picture

```
DDJ-FLX6 (HID/MIDI)                EP147 (app, LD_PRELOAD shims)
      │                                  │
      │  flx6_controls / flx6_bridge     │  subucom frames, udev, /dev/mem,
      │  (src/controller)                │  ALSA 10-ch float dry (audio_shim)
      │                                  ▼
      │                          ┌───────────────────────────┐
      │  tombol → K_* keycode →   │  ctrl_router (agnostic)  │
      └──────────────────────────►│  tulis kontrol DSP → SHM │
                                 └─────────────┬─────────────┘
                                               ▼
                     /dev/shm/xdj_az_shared (xdj_az_shared_t, dsp_seq)
                                               │ dibaca saat dsp_seq berubah
                                               ▼
        audio_shim.c (thread audio, per blok 64 frame)
           10-ch dry float  →  CFX → EQ/Isolator → Fader → Crossfader
                              → Beat FX (master bus) → Master & Cue
                                               │
                                               ▼
        ALSA plug "default" → 4-ch S24_3LE 44.1 kHz → DDJ-FLX6 DAC
```

**Prinsip kunci:** dua proses bertukar data lewat **SHM POSIX** (`dsp_seq`
bump). Thread kontrol (bridge/router) **menulis** field kontrol; thread audio
(`audio_shim`) **membaca** pada perubahan `dsp_seq`. Tak ada shared pointer;
tak ada lock antar-proses di jalur audio.

## 2. Dua jalur kontrol yang mudah tertukar
1. **Transport / hardware FLX6** (jog, fader, LED, subucom frames, MIDI
   telemetry `is_sync`/`is_master`/`is_looping`) → tetap di
   `flx6_bridge.c` (FLX6-specific, hardware).
2. **Kontrol DSP** (mixer gain, EQ, crossfader, Color FX, Beat FX) →
   `ctrl_router.{c,h}` (**controller-agnostic**). Setiap controller
   (FLX6 sekarang; FLX4 nanti) memetakan hardware-nya lalu memanggil
   publisher `ctrl_router_*` yang sama. **Inilah titik hook untuk
   expand ke controller lain** — jangan tulis SHM DSP langsung di
   bridge.

## 3. DSP graph (`src/dsp/`) — pipeline per blok 64 frame
- `cfx/` Color FX: `cfx_dsp.h` = 12 inti efek **portable RRMODS** (plain C,
  no libm, no alloc, rate-independent, caller-supplied delay pool).
  `cfx_bank.{c,h}` = pembungkus per-channel: 4 bank × 4 slot
  (`type = bank*4 + slot`, slot 0 = Off, 16 = Noise+); `wants_pre`
  (Sweep/GComp) vs `wants_post` (Space/Zip/Pitch/FEcho).
  API: `cfx_bank_set` (kontrol) + `cfx_bank_process` (audio).
- `bfx/` Beat FX:
  - **`bfx_fx.{c,h}` = registry DJM A9, AKTIF** di master bus. 11 `bfx_type`
    (0 Off …10 RevRoll). Tipe 1–8 memetakan ke inti `cfx_dsp.h`
    (fecho/space/zip/gcomp/pitch/csweep); tipe 9/10 (Backspin/RevRoll)
    memakai ring `bfx_extra.c`. Wet/dry digabung ke knob COLOR core.
  - engine stock (`bfx_engine` + echo/manager/grid/quantize/control)
    = rekonstruksi firmware 1.08 (hanya Off/Echo), **dormant** —
    `lab_dsp_graph_attach_beat()` tak dipanggil dari `audio_shim.c`.
- root `dsp/`: `dsp_graph.c` (menghubungkan segmen), `dsp_control.c`,
  `eq_channel.c` + `eq_channel_tables.c` (kurva Pioneer otentik,
  `configs/native-channel-eq-tables.bin`), `mix_deck.c`, `headphone_dsp.c`,
  `lab_common.c`, `fast_fz.h` (flush-to-zero FPU ARM64, bit 24 FPCR.FZ +
  bit 25 FPCR.DN).

Detail deskripsi per-efek: lihat `docs/COLORFX.md` & `docs/BEATFX.md`.

## 4. SHM bus (`src/shims/xdj_az_shm.h`, `xdj_az_shared_t`)
Field penting (nama → peran):
- Mixer/EQ: `*gain`, `*eq[3]`, `crossfader`, `cross_assign`, cue/master.
- Color FX: `cfx_bank` (0..3), `cfx_type[4]`, `cfx_color[4]`, `cfx_param[4]`.
- Beat FX: `bfx_type` (0..10, lihat `bfx_fx.h`), `bfx_power` (0/1),
  `bfx_depth` (float 0..1), `bfx_beat_ms` (uint32, satu beat → `bpm=60000/ms`),
  `beat_extra_mode` (**legacy**, ABI-retained, tak lagi dibaca shim).
- Metering/telemetri (audio→kontrol): VU 7-band, LED state, transport.
Konsumsi: `audio_shim` membandingkan `dsp_seq`; hanya field yang berubah
yang di-reinstall (mis. `bfx_fx_set` hanya saat `bfx_type` berubah, agar
state core terjaga).

## 5. Shims (interposisi `LD_PRELOAD`)
- `audio_shim.c` — graph DSP + intercept ALSA (`snd_pcm_open/writei`,
  buffer 1024-frame) + VU metering + Beat FX master. **Artifak utama.**
- `subucom_emu.c` — 4 channel SPI virtual (frame 152-byte + CRC-16/X-25).
- `proc_usb_shim.c` — spoof SoC i.MX6Q, EACCES untuk `/dev/mem`, thermal,
  udev payload mount bersih.
- `env_emu_shim.c` — `fw_printenv` hook, `/tmp/mlan0Addr`.
- `touch_shim.c` — scaling koordinat `[0..2048]→[0..1280,0..800]`.
- `net_shim.c`, `crashcatch.c`, `sem_owner.c` — util.
Rantai preload & cara jalan: `scripts/run_az.sh`; deploy awal:
`scripts/setup_device.sh`.

## 6. Build & verifikasi
- Host **tanpa toolchain**: verifikasi statik hanya. Build/`make check`
  di target Armbian (lihat `CLAUDE.md`).
- DSP = **satu TU** (`libaudio_shim.so`): jaga agar tak ada simbol
  duplikat antar file `DSP_SRCS`, dan semua include nama-bare resolve
  di `INC_FLAGS`.
- Test suite (`make check`): `test_crc16`, `test_subucom`,
  `test_flx6_mapping`.

## 7. Aturan ketat (ulangi: audio-thread)
**NO lock / NO allocation / NO logging di audio thread.** Semua state
statis; pool delay dialokasi sekali di init; efek kekurangan pool →
exact-bypass. Ini sumber stuttering paling umum bila dilanggar.

## 8. Lisensi & hygiene
- Inti RRMODS = **GPL-3.0-or-later** (`cfx_dsp.h`, port `bfx_extra`).
  Lacak di `THIRD_PARTY_NOTICES.md`; pertahankan
  copyright header; jangan beri prefix `rr_` pada nama file.
- Jangan commit: `out/`, `firmware/`, `usr_sbin_unix_update/`, secrets.

## 9. Roadmap / hook expandasi
- **Controller baru (FLX4)**: bikin pemetaan hardware-nya, arahkan ke
  `ctrl_router_*` yang ada — tak perlu tulis ulang publish SHM.
- **Aktifkan engine Beat FX stock**: panggil `lab_dsp_graph_attach_beat()`
  di `audio_shim.c` (saat ini registry `bfx_fx` yang dipakai di master).
- **Perbarui dokumentasi** bila menambah efek: `docs/BEATFX.md`,
  `docs/COLORFX.md`, dan `docs/STATUS.md` §9/§9b.
