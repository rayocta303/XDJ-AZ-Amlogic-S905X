#include "lab_common.h"
#include <string.h>
#include "fast_fz.h"

#define iir_fz(x)    fast_fz(x)
#define iir_mul(a,b) fast_mul(a,b)
#define iir_add(a,b) fast_add(a,b)
#define iir_sub(a,b) fast_sub(a,b)
/* Build with FP contraction disabled. RX3's first two frames use two separate
 * feedback subtractions; later frames sum feedback products first. Keeping
 * this distinction matters for bit-level agreement and block partitioning. */
static float iir_step(float in, float x1, float x2, float y1, float y2,
                  float b0,float b1,float b2,float a1,float a2,int early) {
    float v = iir_add(iir_mul(b0,in),iir_mul(b1,x1));
    v = iir_add(v,iir_mul(b2,x2));
    if (early) { v = iir_sub(v,iir_mul(a1,y1)); v = iir_sub(v,iir_mul(a2,y2)); }
    else { float feedback = iir_add(iir_mul(a1,y1),iir_mul(a2,y2)); v = iir_sub(v,feedback); }
    return v;
}
void iir_reconstructed(const Stereo *in, Stereo *out, const Stereo *c,
                       Stereo *xh, Stereo *yh, size_t n) {
    for (size_t i=0;i<n;i++) {
        Stereo v = {
            iir_step(in[i].l,xh[1].l,xh[0].l,yh[1].l,yh[0].l,
                 c[0].l,c[1].l,c[2].l,c[3].l,c[4].l,i<2),
            iir_step(in[i].r,xh[1].r,xh[0].r,yh[1].r,yh[0].r,
                 c[0].r,c[1].r,c[2].r,c[3].r,c[4].r,i<2)
        };
        xh[0]=xh[1];xh[1]=in[i];yh[0]=yh[1];yh[1]=v;out[i]=v;
    }
}
