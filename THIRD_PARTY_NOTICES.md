# Third-Party Notices

Kode pihak ketiga yang termasuk dalam repo ini.

## Soundpipe (DSP engine library)

- **Author:** Paul Batchelor
- **Upstream:** <https://github.com/PaulBatchelor/Soundpipe>
- **License:** MIT
- **Location:** `library/Soundpipe/` (source tree, MIT-licensed).
- **Status:** Modul Soundpipe (biquad, butlp/buthp/butbp, phaser, comb,
  delay, jcrev/zitarev, noise, bitcrush, clamp, clip, saturator, dll.)
  digunakan sebagai referensi & inti DSP efek. Sesuai kebijakan repo, inti
  yang dipakai di audio thread di-port/di-wrapper sebagai kode C99 murni
  **zero-allocation** (tanpa malloc di `_process`), dipertahankan di
  `src/dsp/` (mis. wrapper EQ biquad & LR4, dan efek Beat/Color FX).
  File `library/Soundpipe/` adalah upstream utuh untuk referensi — tidak
  dikompilasi langsung ke `.so` shim, hanya modul yang perlu yang di-port
  sebagai kode mandiri di `src/dsp/`.

## RRMODS — DIHAPUS (tidak lagi dalam repo)

Core GPL-3.0 RRMODS (`src/dsp/cfx/cfx_dsp.h`, `src/dsp/bfx/bfx_extra.c/.h`)
dan cluster engine Beat FX stock (`bfx_engine/echo/manager/grid/quantize/
control`) **telah dihapus total** dari `master` (2026-12) karena:
1. Kode efeknya dianggap bug/tidak sesuai karakter XDJ-AZ.
2. Menghapus ketergantungan pada vtable firmware RRMODS & GPL dependency.
Semua efek kini dibangun dari referensi Soundpipe (MIT) + kode mandiri,
sehingga repo **bebas dependency GPL**.
