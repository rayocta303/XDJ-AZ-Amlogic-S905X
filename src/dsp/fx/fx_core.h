/* fx_core.h -- Universal Soundpipe FX wrapper interface. */
#ifndef FX_CORE_H
#define FX_CORE_H

#include "lab_common.h"

typedef enum {
    FX_ECHO,
    FX_DELAY,
    FX_REVERB,
    FX_FLANGER,
    FX_PHASER,
    FX_FILTER,
    FX_BITCRUSH,
    FX_TYPE_COUNT
} FxType;

/* Wrapper state untuk semua efek Soundpipe */
typedef struct {
    FxType type;
    void *instance;
    float color;
    float param;
    float fs;
    /* Buffer internal jika diperlukan (zero-allocated saat init) */
    float *buffer;
    int buffer_len;
} FxCore;

/* API Efek: Semua dijamin zero-allocation di audio thread */
int fx_core_init(FxCore *fx, FxType type, float fs);
void fx_core_set(FxCore *fx, float color, float param);
void fx_core_process(FxCore *fx, const Stereo *in, Stereo *out, int n);
void fx_core_free(FxCore *fx);

#endif
