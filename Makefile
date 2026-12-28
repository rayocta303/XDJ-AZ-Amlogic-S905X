# Makefile — AlphaTheta XDJ-AZ Shims & Runtime for Armbian Amlogic S905X
# Clean, modular C build with native AArch64 and cross-compile support.
# Layout: headers are colocated with their sources (no top-level include/ dir).

CROSS_COMPILE ?=
CC            ?= $(CROSS_COMPILE)gcc
CFLAGS        ?= -O2 -Wall -Wextra -fPIC -pthread -std=gnu11 -D_GNU_SOURCE
LDFLAGS       ?= -shared -ldl -lpthread -lrt -lm

SRC_DIR       := src
OUT_DIR       := out
TEST_DIR      := tests

# Colocated header dirs (bare-name includes resolve across module boundaries;
# DSP is grouped into src/dsp/{bfx,cfx} with shared/core files at the root)
INC_FLAGS     := -I$(SRC_DIR)/shims -I$(SRC_DIR)/dsp -I$(SRC_DIR)/dsp/bfx -I$(SRC_DIR)/dsp/cfx -I$(SRC_DIR)/dsp/eq -I$(SRC_DIR)/dsp/fx -I$(SRC_DIR)/controller -I$(SRC_DIR)/patch

# Shims required for hardware emulation
HW_SHIMS      := $(OUT_DIR)/libsubucom_emu.so \
                 $(OUT_DIR)/libproc_usb_shim.so \
                 $(OUT_DIR)/libenv_emu_shim.so \
                 $(OUT_DIR)/libnet_shim.so \
                 $(OUT_DIR)/libcrashcatch.so \
                 $(OUT_DIR)/libtouch_shim.so \
                 $(OUT_DIR)/libaudio_shim.so

# Shims required for graphics and performance optimization
OPT_SHIMS     := $(OUT_DIR)/ximage_fast24.so \
                 $(OUT_DIR)/fractional_grid.so \
                 $(OUT_DIR)/fractional_grid_span.so \
                 $(OUT_DIR)/sem_owner.so \
                 $(OUT_DIR)/libaz_patch_mod.so

# Standalone controller bridges & input daemons
BINARIES      := $(OUT_DIR)/flx6_controls \
                 $(OUT_DIR)/vnc_touch_bridge

# Test binaries
TEST_BINARIES := $(OUT_DIR)/test_crc16 \
                 $(OUT_DIR)/test_subucom \
                 $(OUT_DIR)/test_flx6_mapping \
                 $(OUT_DIR)/test_dsp_fx

ALL_TARGETS   := $(HW_SHIMS) $(OPT_SHIMS) $(BINARIES)

all: $(OUT_DIR) $(ALL_TARGETS)

$(OUT_DIR):
	mkdir -p $(OUT_DIR)

# Hardware Shims
$(OUT_DIR)/libsubucom_emu.so: $(SRC_DIR)/shims/subucom_emu.c $(SRC_DIR)/shims/xdj_az_abi64.h $(SRC_DIR)/shims/subucom_protocol.h
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS)

$(OUT_DIR)/libproc_usb_shim.so: $(SRC_DIR)/shims/proc_usb_shim.c
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS)

$(OUT_DIR)/libenv_emu_shim.so: $(SRC_DIR)/shims/env_emu_shim.c
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS)

$(OUT_DIR)/libnet_shim.so: $(SRC_DIR)/shims/net_shim.c
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS)

$(OUT_DIR)/libcrashcatch.so: $(SRC_DIR)/shims/crashcatch.c
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS)

TOUCH_SRCS    := $(SRC_DIR)/shims/touch_shim.c \
                 $(SRC_DIR)/shims/fx_zone.c \
                 $(SRC_DIR)/shims/fx_paint.c

$(OUT_DIR)/libtouch_shim.so: $(TOUCH_SRCS)
	$(CC) $(CFLAGS) $(INC_FLAGS) $^ -o $@ $(LDFLAGS) -lm -lX11

# DSP source layout: cfx/ (Color FX bank on FxCore), bfx/ (Beat FX on FxCore),
# eq/ (RBJ biquad + LR4 isolator manager), fx/ (universal Soundpipe FX core),
# and the shared pipeline core (mix/graph/control/headphones).
DSP_SRCS      := $(SRC_DIR)/dsp/cfx/cfx_bank.c \
                 $(SRC_DIR)/dsp/bfx/bfx_fx.c \
                 $(SRC_DIR)/dsp/eq/eq_manager.c \
                 $(SRC_DIR)/dsp/fx/fx_core.c \
                 $(SRC_DIR)/dsp/mix_deck.c \
                 $(SRC_DIR)/dsp/dsp_graph.c \
                 $(SRC_DIR)/dsp/dsp_control.c \
                 $(SRC_DIR)/dsp/headphone_dsp.c

DSP_OPT_FLAGS ?= -O3 -fno-math-errno

$(OUT_DIR)/libaudio_shim.so: $(SRC_DIR)/shims/audio_shim.c $(DSP_SRCS)
	$(CC) $(CFLAGS) $(DSP_OPT_FLAGS) $(INC_FLAGS) $^ -o $@ $(LDFLAGS) -lasound

# Performance Shims
$(OUT_DIR)/ximage_fast24.so: $(SRC_DIR)/shims/ximage_fast24.c
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS) -lX11 -lXext 2>/dev/null || $(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS)

$(OUT_DIR)/fractional_grid.so: $(SRC_DIR)/shims/fractional_grid.c
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS) -lm

$(OUT_DIR)/fractional_grid_span.so: $(SRC_DIR)/shims/fractional_grid_span.c
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS) -lm

$(OUT_DIR)/sem_owner.so: $(SRC_DIR)/shims/sem_owner.c
	$(CC) $(CFLAGS) $(INC_FLAGS) $< -o $@ $(LDFLAGS)

PATCH_SRCS    := $(SRC_DIR)/patch/az_patch_mod.c \
                 $(SRC_DIR)/patch/patch_beat_fx.c \
                 $(SRC_DIR)/patch/patch_mods.c \
                 $(SRC_DIR)/patch/patch_update_hide.c \
                 $(SRC_DIR)/patch/patch_spin_back.c \
                 $(SRC_DIR)/patch/patch_beat_jump.c \
                 $(SRC_DIR)/patch/patch_streaming_key.c \
                 $(SRC_DIR)/patch/patch_wave_zoom.c

$(OUT_DIR)/libaz_patch_mod.so: $(PATCH_SRCS) $(wildcard $(SRC_DIR)/patch/*.h)
	$(CC) $(CFLAGS) $(INC_FLAGS) $(PATCH_SRCS) -o $@ $(LDFLAGS)

# FLX6 Hardware Bridge (Modular ctrl_map + map_flx6 + flx6_bridge + padmode + vu + led)
FLX6_SRCS     := $(SRC_DIR)/controller/flx6_main.c \
                 $(SRC_DIR)/controller/map_flx6.c \
                 $(SRC_DIR)/controller/ctrl_map.c \
                 $(SRC_DIR)/controller/flx6_bridge.c \
                 $(SRC_DIR)/controller/ctrl_router.c \
                 $(SRC_DIR)/controller/padmode_zone.c \
                 $(SRC_DIR)/controller/rbp_vu.c \
                 $(SRC_DIR)/controller/rbp_led.c

$(OUT_DIR)/flx6_controls: $(FLX6_SRCS) $(SRC_DIR)/controller/ctrl_map.h $(SRC_DIR)/controller/flx6_bridge.h $(SRC_DIR)/controller/ctrl_router.h $(SRC_DIR)/controller/padmode_zone.h $(SRC_DIR)/controller/rbp_vu.h $(SRC_DIR)/controller/rbp_led.h $(SRC_DIR)/shims/xdj_az_abi64.h $(SRC_DIR)/shims/xdj_az_shm.h
	$(CC) -O2 -Wall -Wextra -pthread -std=gnu11 -D_GNU_SOURCE $(INC_FLAGS) $(FLX6_SRCS) -o $@ -lrt -lm

# VNC / Web Remote Real-Time Touch Bridge
$(OUT_DIR)/vnc_touch_bridge: $(SRC_DIR)/controller/vnc_touch_bridge.c
	$(CC) -O2 -Wall -Wextra -pthread -std=gnu11 -D_GNU_SOURCE $< -o $@ -lX11 -lXtst

# Tests
tests: $(OUT_DIR) $(TEST_BINARIES)

$(OUT_DIR)/test_crc16: $(TEST_DIR)/test_crc16.c $(SRC_DIR)/shims/subucom_protocol.h
	$(CC) -O2 -Wall $(INC_FLAGS) $< -o $@

$(OUT_DIR)/test_subucom: $(TEST_DIR)/test_subucom.c $(SRC_DIR)/shims/subucom_protocol.h
	$(CC) -O2 -Wall $(INC_FLAGS) $< -o $@

TEST_FLX6_SRCS := $(TEST_DIR)/test_flx6_mapping.c \
                  $(SRC_DIR)/controller/map_flx6.c \
                  $(SRC_DIR)/controller/ctrl_map.c \
                  $(SRC_DIR)/controller/flx6_bridge.c \
                  $(SRC_DIR)/controller/ctrl_router.c \
                  $(SRC_DIR)/controller/padmode_zone.c \
                  $(SRC_DIR)/controller/rbp_vu.c \
                  $(SRC_DIR)/controller/rbp_led.c

$(OUT_DIR)/test_flx6_mapping: $(TEST_FLX6_SRCS) $(SRC_DIR)/controller/ctrl_map.h $(SRC_DIR)/controller/flx6_bridge.h $(SRC_DIR)/controller/ctrl_router.h $(SRC_DIR)/controller/padmode_zone.h $(SRC_DIR)/controller/rbp_vu.h $(SRC_DIR)/controller/rbp_led.h $(SRC_DIR)/shims/xdj_az_abi64.h
	$(CC) -O2 -Wall -pthread $(INC_FLAGS) $(TEST_FLX6_SRCS) -o $@ -lrt -lm

# Deterministic DSP unit tests: link the real DSP modules (eq_manager,
# fx_core, cfx_bank, bfx_fx, mix_deck, dsp_graph) and verify exact-bypass
# rules, every effect altering signal, and NaN/Inf safety.
DSP_TEST_SRCS := $(TEST_DIR)/test_dsp_fx.c \
                 $(SRC_DIR)/dsp/cfx/cfx_bank.c \
                 $(SRC_DIR)/dsp/bfx/bfx_fx.c \
                 $(SRC_DIR)/dsp/eq/eq_manager.c \
                 $(SRC_DIR)/dsp/fx/fx_core.c \
                 $(SRC_DIR)/dsp/mix_deck.c \
                 $(SRC_DIR)/dsp/dsp_graph.c

$(OUT_DIR)/test_dsp_fx: $(DSP_TEST_SRCS) $(SRC_DIR)/dsp/cfx/cfx_bank.h $(SRC_DIR)/dsp/bfx/bfx_fx.h $(SRC_DIR)/dsp/eq/eq_manager.h $(SRC_DIR)/dsp/fx/fx_core.h $(SRC_DIR)/dsp/mix_deck.h $(SRC_DIR)/dsp/dsp_graph.h $(SRC_DIR)/dsp/lab_common.h
	$(CC) -O2 -Wall $(INC_FLAGS) $(DSP_TEST_SRCS) -o $@ -lm

check: tests
	@echo "=== Running Automated Test Suite ==="
	@$(OUT_DIR)/test_crc16
	@$(OUT_DIR)/test_subucom
	@$(OUT_DIR)/test_flx6_mapping
	@$(OUT_DIR)/test_dsp_fx
	@echo "=== All Tests Passed! ==="

clean:
	rm -rf $(OUT_DIR)

.PHONY: all tests check clean
