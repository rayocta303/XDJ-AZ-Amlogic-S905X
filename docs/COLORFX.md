# Color FX (XDJ-AZ)

Dokumentasi modul Color FX (CFX) software-based XDJ-AZ (EP147) pada Armbian
Amlogic S905X. Color FX = bank efek "warna" yang di-apply ke tiap channel
(D1/D2) pada jalur master, setara efek FX per-deck di hardware mixer asli
FPGA/AKM (yang tidak ada di board ini).

Komponen (di `src/dsp/cfx/`):
- `cfx_dsp.h` — **intinya 12 efek** (RRMODS, GPL-3.0, header-only, plain C,
  no libm, no alokasi, rate-independent). Lihat `THIRD_PARTY_NOTICES.md`.
- `cfx_bank.{c,h}` — pembungkus per-channel: memilih bank + efek, routing
  pre/post, dan memproses 4 slot warna sekaligus.

---

## 1. Inti efek — `src/dsp/cfx/cfx_dsp.h`

Setiap inti punya API seragam:
`<name>_init(x, fs, color[, mem, cap])`, `<name>_set(x, color)`,
`<name>_param(x, p, now)`, opsional `<name>_bpm(x, bpm)`, dan
`<name>_process(x, in, out, n)` (in/out boleh alias, interleaved stereo float).

Konvensi kontrol (sama untuk semua):
- **COLOR** `v` (0..1) → step = `int(v*1023)>>2` (0..255). Step **126..129 =
  neutral (exact bypass)**; 126 step per side.
- **PARAMETER** `p` (-1..0..+1), `p = 0` → **bit-identik**.
- Konstanta: `CFX_CTRL`=16 frame, `CFX_KNOB_MS`=5.0f, `CFX_ENGAGE`=42.0f,
  `CFX_IN_MAX`=8.0f.
- Helpers pool: `cfx_space_floats`, `cfx_zip_floats`, `cfx_pitch_floats`,
  `cfx_jet_floats` (ukuran delay pool).

| Inti | Struktur | Deskripsi | PARAMETER | Memory pool | `_bpm` |
|---|---|---|---|---|:--:|
| Crush | `cfx_crush` | bit 16→3, decimation + LPF 12 kHz | depth × `2^p` | — | |
| Sweep | `cfx_sweep` | R: HPF 20 Hz→1 kHz + LPF 20 kHz→4 kHz (4th order, +6 dB); L: hit gate (buka saat hit, hold 1/4→1/16 beat) | arah sweep | — | |
| Space | `cfx_space` | reverb: 8 comb + 4 all-pass | karakter reverb | `cfx_space_floats` | |
| Noise | `cfx_noise` | generator xorshift32 | ×`4^p` (−12 dB L / +12 dB R) | — | |
| Pitch | `cfx_pitch` | resampling shift + splicing zero-crossing, latensi 6–34 ms | shift | `cfx_pitch_floats` | |
| Jet | `cfx_jet` | comb filter, TC 10 ms | resonansi `0.55+0.35p` | `cfx_jet_floats` | |
| GComp | `cfx_gcomp` | gate/comp ratio 1:1→6:1 | attack (30 ms L, 0.1 ms R) | — | ✓ |
| FEcho | `cfx_fecho` | dub echo, delay = ½ beat @BPM | feedback (0.50 c, 0.20 L, 0.85 R) | `cfx_fecho_floats` | ✓ |
| Trem | `cfx_trem` | tremolo, 4 zona/side | depth (0.8 c, 0.3 L, 1.0 R) | — | ✓ |
| Zip | `cfx_zip` | modulated delay, beat-synced | panjang zip | `cfx_zip_floats` | ✓ |
| CSweep | `cfx_csweep` | L: notch 8 kHz→100 Hz; R: band-pass 200 Hz→8 kHz | Q | — | ✓ |
| Vowel | `cfx_vowel` | 3 band-pass formant; knob memindah ah/oh/oo (L) → eh/ee (R) | resonansi Q | — | |

> Core dengan delay pool **wajib** dapat `mem`/`cap` saat init; bila pool
> kurang besar, core tsb menjadi exact-bypass (aman).

---

## 2. Bank & routing — `src/dsp/cfx/cfx_bank.{c,h}`

`cfx_bank` menampung 4 slot warna per-channel. Identitas efek:
`type = bank*4 + slot`, slot `0` = Off, total 0..15, dan `16` = Noise+
(spesial). Layout 4 bank × 4 slot:

| Slot | Bank 0 | Bank 1 | Bank 2 | Bank 3 |
|:---:|---|---|---|---|
| 0 | Off | Off | Off | Off |
| 1 | Sweep | Crush | Trem | Vowel |
| 2 | Space | Jet | Zip | Pitch |
| 3 | Noise | GComp | CSweep | FEcho |

- **Routing pre/post** (per efek): `wants_post` = Space/Zip/Pitch/FEcho
  (setelah stage lain); `wants_pre` = Sweep/GComp (di depan).
- API: `cfx_bank_set` (thread kontrol: pilih bank + efek) dan
  `cfx_bank_process` (thread audio: proses stereo).
  > Catatan: dahulu ada bug duplikat simbol `cfx_bank_set` (shadowing
  `cfx_bank_process`) yang memblokir compile — kini dirapikan jadi satu
  `cfx_bank_process`.

---

## 3. Pemetaan tombol FLX6 (SCFX) → bank

DDJ-FLX6 punya tombol efek SCFX yang dipetakan lewat
`flx6_bridge.c` (`K_FILTER`, `K_DUBECHO`, `K_NOISE` → slot 1/2/3 bank aktif;
`K_SWEEP` → bank berikutnya; `K_SPACE` → bank sebelumnya; `K_CRUSH` →
FX off) dan `K_COLOR` per channel → `cfx_color[ch]` (knob warna).
Field SHM terkait: `cfx_bank`, `cfx_type[4]`, `cfx_color[4]`,
`cfx_param[4]`.

Alur (sama seperti Beat FX): tombol → `flx6_bridge.c` → `ctrl_router.c`
(`ctrl_router_publish_cfx` / `ctrl_router_set_cfx_color`) → SHM
→ `audio_shim.c` (`sync_dsp_from_shm`) → `cfx_bank_process` per blok.

---

## 4. Aturan thread (audio-thread safety)
- Delay pool dialokasi **sekali** di init, **bukan** di thread audio.
- Thread audio (`cfx_bank_process`): **no lock, no allocation, no logging**;
  state statis per channel.
- Kontrol (SHM) hanya mengganti bank/efek/knob; tidak menyentuh pointer.

---

## 5. Provenance / lisensi
Inti efek di `cfx_dsp.h` berasal dari **RRMODS, berlisensi GPL-3.0-or-later**
(dilacak di `THIRD_PARTY_NOTICES.md`). Nama file dipertahankan apa adanya
(`cfx_dsp.h`, tanpa prefix `rr_`), dan copyright header dipertahankan.
Pembungkus `cfx_bank.{c,h}` milik proyek AZ.
