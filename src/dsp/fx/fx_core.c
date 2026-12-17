#include "fx_core.h"
#include "sporth.h" // Soundpipe main header
#include <stdlib.h>

// Wrapper untuk core Soundpipe
typedef struct {
    sp_delay *delay;
    sp_revsc *rev;
    // ... pointer modul lain
} FxInstances;

int fx_core_init(FxCore *fx, FxType type, float fs) {
    fx->type = type;
    fx->fs = fs;
    sp_data *sp;
    sp_create(&sp);
    sp->sr = (int)fs;

    switch(type) {
        case FX_ECHO:
            sp_delay_create((sp_delay**)&fx->instance);
            sp_delay_init(sp, (sp_delay*)fx->instance, 2.0f);
            break;
        // Tambahkan inisialisasi lain
    }
    return 1;
}

void fx_core_process(FxCore *fx, const Stereo *in, Stereo *out, int n) {
    // Loop pemrosesan per frame menggunakan Soundpipe
    for(int i=0; i<n; i++) {
        // Panggil core Soundpipe (sp_delay_compute dll)
    }
}
