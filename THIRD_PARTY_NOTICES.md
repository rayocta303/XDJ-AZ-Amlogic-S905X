# Third-Party Notices

Kode pihak ketiga yang termasuk dalam repo ini.

## RRMODS (Pioneer XDJ-RR mods)

- **Author:** Johan Li
- **Upstream:** <https://github.com/DJJohanLi/RRMODS>
- **License:** GPL-3.0-or-later
- **Files diambil:**
  - `src/dsp/cfx/cfx_dsp.h` — salinan header-only dari `RRMODS/source/src/mods/colorfx/cfx_dsp.h`
    (13 inti Color FX: Crush, Sweep, Space, Noise, Pitch, Jet, Gate/Comp,
    Filter Echo, Tremolo, Zip, Classic Sweep, Vowel). Plain C, tanpa libm,
    tanpa alokasi, rate-independent. Copyright header asli dipertahankan di
    file-nya.
  - `src/dsp/bfx/bfx_extra.c` / `src/dsp/bfx/bfx_extra.h` — port algoritma
    `RRMODS/source/src/mods/beatx/beatx.c` (Backspin & Rev Roll: ring-buffer
    + interpolasi linear + spin curve). Adaptasi: ring di-feed dari pipeline
    DSP AZ (bukan hook vtable firmware RR), beat-length & depth diberikan
    caller per block. (Dinamai ulang dari `beat_extra.*` & dipindah ke
    folder `src/dsp/bfx/`, 2026-12.)

Catatan: engine Beat FX DJM A9 (`src/dsp/bfx/bfx_fx.{c,h}`, 2026-12) adalah
kode AZ **baru** (bukan turunan RRMODS); ia hanya **memakai** inti
`src/dsp/cfx/cfx_dsp.h` & `src/dsp/bfx/bfx_extra.c` milik RRMODS di atas.
Inti tersebut tetap di bawah GPL-3.0.

**Mekanisme yang TIDAK diambil** (ketergantungan pada alamat vtable firmware
RR 1.08, tidak kompatibel EP147/XDJ-AZ): `RRMODS/source/src/mods/colorfx/
colorfx.c`, `RRMODS/source/src/mods/beatx/rrm_bfx.c`, core `rrm_*`, dan
`rrm_cfg`.

Karena kode ini GPL-3.0-or-later, derivatif yang distribusikan sebagai satu
paket harus mengikuti syarat lisensinya.
