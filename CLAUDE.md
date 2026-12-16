# CLAUDE.md — panduan kerja AI Agent di repo XDJ-AZ (EP147)

Repo ini mem-port **AlphaTheta XDJ-AZ (`EP147`, v1.30)** — sebuah **DJ Player** —
ke board **Amlogic S905X / Armbian (AArch64, 2 GB)**. Karena `EP147` hanya
Player (DSP aslinya di mixer/hardware FPGA/AKM yang tak ada di board ini),
seluruh DSP (routing + pemrosesan audio) di-emulasikan **software-based di CPU**.

> Bahasa kerja: **Indonesia** (balas user dalam bahasa Indonesia; istilah teknis
> boleh tetap Inggris). Baca `AGENT.md` untuk peta arsitektur lengkap.

## Tidak ada toolchain di host (PENTING)
- Windows host ini **tidak punya** `make`/`gcc`/Python. **JANGAN build lokal.**
- Semua build & uji dijalankan di **target Armbian S905X**. Di host hanya
  verifikasi **statik** (grep, cek include resolve, struktur).
- Komando target yang perlu dilaporkan/dijalankan di sana:
  - `make clean && make`  → build semua `.so` & `flx6_controls`
  - `make check`          → test suite (crc16, subucom, flx6_mapping)

## Cara build (ringkas)
- Include di-resolve **nama-bare** lewat `INC_FLAGS`
  (`-I src/shims -I src/dsp -I src/dsp/bfx -I src/dsp/cfx -I src/controller -I src/patch`).
  Header **co-located** dengan `.c`-nya (tidak ada dir `include/`).
- DSP dikompilasi jadi **satu build unit**: `libaudio_shim.so`
  (`audio_shim.c` + seluruh `DSP_SRCS`). Pindahkan file ke subfolder
  `bfx/`/`cfx/` aman **selama** subfolder itu ada di `INC_FLAGS` — tak perlu
  ubah `#include`.
- Artifact → `out/`: shims `lib*.so`, `flx6_controls`, `vnc_touch_bridge`,
  `libaz_patch_mod.so`. `out/`, `firmware/`, `usr_sbin_unix_update/` =
  artifact, jangan di-commit.

## Layout `src/`
- `shims/` — rantai `LD_PRELOAD` (intercept ALSA, /proc, /dev/mem, subucom,
  touch, env) + `audio_shim.c` (graph DSP utama) + `xdj_az_shm.h` (SHM bus).
- `dsp/` — DSP software:
  - `cfx/` — **Color FX**: `cfx_dsp.h` (12 inti RRMODS, GPL-3.0, header-only) +
    `cfx_bank.{c,h}` (4-bank, 4 slot/channel, pre/post routing).
  - `bfx/` — **Beat FX**: `bfx_fx.{c,h}` (registry DJM A9, **aktif** di master
    bus), `bfx_extra.{c,h}` (ring Backspin/Rev Roll), engine stock
    `bfx_engine`/`bfx_echo`/`bfx_manager`/`bfx_grid`/`bfx_quantize`/`bfx_control`
    (**dormant**, tak di-attach ke graph).
  - root `dsp/` — pipeline bersama: `dsp_graph`, `dsp_control`, `eq_channel`(+tables),
    `mix_deck`, `headphone_dsp`, `lab_common`, `fast_fz.h`.
- `controller/` — `flx6_*` (bridge hardware DDJ-FLX6, FLX6-specific) +
  `ctrl_router.{c,h}` (layer **controller-agnostic**: publish kontrol DSP ke
  SHM; titik hook untuk FLX4/dll).
- `patch/` — binary patches `libaz_patch_mod.so` (unlock FPS, disable caution,
  dll).

## Konvensi & aturan wajib
- **Audio thread** (`*_process`, jalan di thread audio `audio_shim`):
  **NO lock, NO allocation, NO logging.** State statis; delay pool
  caller-supplied, dialokasi **sekali** di init. Bila pool tak cukup → efek
  jadi exact-bypass (aman, tak boleh crash).
- **Knob bypass/neutral (cfx)**: COLOR `0.5` = exact bypass; PARAMETER `0` =
  bit-identik. Wet/dry Beat FX digabung ke knob COLOR (bukan post-mix),
  jadi aman in-place (in==out alias).
- **SHM bus** = `/dev/shm/xdj_az_shared` (`xdj_az_shared_t`), dikonsumsi
  `audio_shim` saat `dsp_seq` berubah. Kontrol ditulis di thread control
  (ctrl_router), dibaca di audio thread.
- **Lisensi**: inti RRMODS (`cfx_dsp.h`, `bfx_extra` = port beatx) =
  **GPL-3.0-or-later**, dilacak di `THIRD_PARTY_NOTICES.md`. Nama file
  dipertahankan apa adanya (`cfx_dsp.h`, tak memakai prefix `rr_`);
  copyright header dipertahankan. Pembungkus AZ = proprietary.
- Jangan commit secrets (`.env`, credentials, `.claude/settings.local.json`).

## Commit
- Trailer wajib di akhir pesan commit:
  `Co-Authored-By: Claude Code <noreply@anthropic.com>`
- (Untuk PR) trailer deskripsi: `🤖 Generated with [Claude Code](https://claude.com/claude-code)`
- Commit per fase; pesan ringkas `scope: ...`.

## Verifikasi cepat (statik, host)
1. Setiap `#include` nama-bare resolve di satu dir `INC_FLAGS`.
2. Semua path di `DSP_SRCS`/`FLX6_SRCS` ada & sesuai `git status` rename.
3. Tak ada simbol duplikat per build unit (contoh bug lama: `cfx_bank.c`
   mendefinisikan `cfx_bank_set` dua× yang shadowing `cfx_bank_process`).
4. `grep -r "src/mods\|azmod" Makefile src scripts` → 0 (modul azmod sudah
   dihapus total; ref `azmod-crash.log` di `patch/` = crash-reporter, biarkan).
