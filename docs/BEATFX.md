# Beat FX (XDJ-AZ)

Dokumentasi modul Beat FX software-based XDJ-AZ (EP147) pada Armbian Amlogic
S905X. Karena EP147 hanyalah **Player** (DSP aslinya di mixer/hardware
FPGA/AKM yang tidak ada di board ini), seluruh Beat FX di-emulasikan di CPU.

Ada **dua lapisan** Beat FX di `src/dsp/bfx/`:

| Lapisan | File | Status |
|---|---|---|
| **DJM A9 registry** (aktif) | `bfx_fx.{c,h}` | Menjalankan di master bus sekarang |
| Engine stock `LabBeatFx` (Off/Echo) | `bfx_engine.c` + `bfx_echo/manager/grid/quantize/control` | Direkonstruksi, **dormant** (belum di-attach ke graph) |
| Ring Backspin / Rev Roll | `bfx_extra.{c,h}` (port RRMODS, GPL-3.0) | Dipakai `bfx_fx` untuk tipe 9/10 |

Dokumen ini berfokus pada **registry DJM A9** (`bfx_fx`) yang aktif.

---

## 1. Registry DJM A9 — `src/dsp/bfx/bfx_fx.{c,h}`

Satu unit Beat FX pada **master bus**. Tipe dipilih lewat SHM field
`bfx_type` (0..10). Daftar efek setara DJM A9 + extra:

| `bfx_type` | Efek | Inti (core) | Catatan |
|:---:|---|---|---|
| 0 | Off | passthrough | exact bypass |
| 1 | Echo | `cfx_fecho` | filtered dub echo, BPM-synced |
| 2 | Delay | `cfx_fecho` | delay pendek, ringan filter |
| 3 | Reverb | `cfx_space` | room/plate (delay-line comb+APF) |
| 4 | Flanger | `cfx_zip` | modulated delay, beat-synced |
| 5 | Transient | `cfx_gcomp` | hit gate / compressor |
| 6 | Pitch | `cfx_pitch` | resampling pitch shifter |
| 7 | Spiral | `cfx_csweep` | swept-band notch/band-pass |
| 8 | Roll | `cfx_fecho` | repeat rapat (feedback tinggi) |
| 9 | Backspin | ring `bfx_extra` (mode 1) | reverse spin dari ring history |
| 10 | Rev Roll | ring `bfx_extra` (mode 2) | roll mundur dari ring |

Core `cfx_*` diambil dari `src/dsp/cfx/cfx_dsp.h` (RRMODS, GPL-3.0 — lihat
`THIRD_PARTY_NOTICES.md`). Inti-inti itu **plain C, tanpa libm, tanpa alokasi,
rate-independent**.

### Desain wet/dry (penting)
Wet/dry **tidak** memakai post-mix terpisah. Ia digabung ke **knob COLOR**
core-nya: setiap tipe punya `sig_color` (karakter penuh) dan `sig_param`
tetap, dan value live dihitung sebagai

```
live = 0.5 + (sig_color - 0.5) * eff        eff = bfx_power ? bfx_depth : 0
```

Netral `0.5` = exact bypass; chase 5 ms core memberi fade on/off. Karena core
cfx **in-place safe** (in & out boleh sama buffer), ini aman aliasing —
`audio_shim.c` memang memanggil `bfx_fx_process(in, in, ...)`. Pool delay
(caller-supplied) melayani core yang butuh memory (fecho/space/zip/pitch);
pool terlalu kecil → core tsb exact-bypass.

---

## 2. Alur data (FLX6 → DSP)

```
DDJ-FLX6 (FX selector + Depth + Beat FX ON/OFF)
        │  map_flx6.c: slot → posisi native FX (0,1,3,4,6,9)
        ▼
flx6_bridge.c  K_BFXTYPE / K_BFX / K_DEPTH
        │  flx6_bfx_to_registry(): posisi native → BFX_*
        ▼
ctrl_router.c  (layer controller-agnostic)
   ctrl_router_set_bfx_type / _power / _depth / _beat_ms
        ▼
SHM  xdj_az_shared_t :  bfx_type, bfx_power, bfx_depth, bfx_beat_ms
        │  dibaca audio_shim.c saat dsp_seq berubah
        ▼
audio_shim.c  (thread audio)
   sync_dsp_from_shm() → bfx_fx_set(&g_bfx_fx, bfx_type)   [control]
   per blok 64-frame: bfx_fx_process(...) di master L/R       [audio]
        ▼
   core cfx_*  atau  ring bfx_extra   (Backspin/RevRoll)
```

- `bfx_type` hanya di-reinstall saat berubah (`g_last_bfx_type`), agar state
  core aktif tetap terjaga antar update kontrol.
- `bfx_beat_ms` (satu beat, ms) → di-derive `bpm = 60000 / bfx_beat_ms` untuk
  core rate-dependent (fecho/zip/gcomp).
- Posisi native rbp yang terpetakan (tabel bersama `src/controller/bfx_native_map.h`,
  dipakai tombol slot FLX6 **dan** picker kaca): slot 6 = Echo(native 1),
  Reverb(5), Spiral(3), Transient(10), Roll(11), Flanger(6) — nilai native ini
  sama persis dengan posisi `MIXER_OFF_FX_SEL` yang dituliskan, sehingga
  panel/kaca melabeli dengan nama native yang benar, dan engine memetakan ke
  registry DJM A9 lewat tabel yang satu itu. 8 baris kaca lainnya (PING PONG,
  HELIX, PHASER, FILTER, TRIPLET FILTER, PITCH, VINYL BRAKE…) dipetakan ke core
  terdekat. Backspin/RevRoll (9/10) **host-only** — dituliskan via `bfx_type`
  dari host, tidak terjangkau tombol FLX6.

> `beat_extra_mode` (SHM) adalah field legacy (ring `bfx_extra` lama); kini
> ditiadakan fungsinya oleh `bfx_type` (engine mengemudikan ring secara
> internal). Field dipertahankan demi stabilitas ABI.

---

## 3. Aturan thread (audio-thread safety)
- **Init / pool**: dialokasi **sekali** di `audio_shim` saat `init_dsp()`
  (`bfx_fx_pool_size()` + buffer `s_bfx_pool[]`), **bukan** di thread audio.
- **Kontrol** (thread control): `bfx_fx_set`, pembaruan SHM.
- **Audio** (thread audio, `bfx_fx_process`): **no lock, no allocation, no
  logging**. Semua state statis pada `LabBfxFx`.
- Tipe `BFX_BACKSPIN`/`BFX_REVROLL` menjalankan ring `bfx_extra` (feed + run
  per blok), punya fade dry/wet sendiri.

---

## 4. API `bfx_fx.h` (ringkas)
```c
int  bfx_fx_pool_size(float fs);                       /* float count pool */
int  bfx_fx_init(LabBfxFx*, float fs, float* pool, int cap);
int  bfx_fx_set(LabBfxFx*, unsigned type);             /* BFX_*, control */
void bfx_fx_process(LabBfxFx*, const Stereo* in, Stereo* out, int n,
                    int on, float depth, uint32_t beat_ms, float bpm); /* audio */
int  bfx_fx_reset(LabBfxFx*);
```

---

## 5. Engine stock `LabBeatFx` (dormant) — referensi
File `bfx_engine.c` (dan keluarga `bfx_*`) adalah rekonstruksi efek Beat FX
native firmware 1.08 (**hanya Off & Echo aktif**). Komponen:
- `bfx_engine.{c,h}` — `LabBeatFx` (memiliki `EchoAudio` + ring 352800 frame
  ≈ 8 s, `BeatManagerEcho`, `EchoQuantize`, `EchoPlayerFixture`,
  `BeatGridBinding`).
- `bfx_echo.{c,h}` — delay line + feedback + crossfade delay tap.
- `bfx_manager.{c,h}` — state machine Off↔Echo, beat division (12 pilihan),
  fade pindah efek.
- `bfx_grid.{c,h}` — snapshot beat-grid immutable + binding.
- `bfx_quantize.c` — echo time di-lock ke grid beat source deck.
- `bfx_control.c` — `echo_control()` aksi gate/dry/wet.

Untuk mengaktifkan engine stock, `lab_dsp_graph_attach_beat()` (di `dsp_graph`)
belum dipanggil dari `audio_shim.c`; saat ini master bus memakai registry
DJM A9 di atas.
