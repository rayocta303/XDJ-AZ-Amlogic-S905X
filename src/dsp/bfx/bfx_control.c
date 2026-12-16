/* bfx_control.c -- echo_control(): the EchoControl action handler.
 *
 * Interprets the ECHO_* actions (INIT / KEEP / TIME / ON / OFF / DEPTH) and
 * retargets the gate/dry/wet EchoRamps. The DEPTH action converts the 0..1
 * wet/dry depth into dry/wet gain targets with the native piecewise curve
 * (a hard cutoff just below 0.01 and just above 0.99, linear ramps between),
 * so the echo is exact-bypass at depth 0 and exact-wet at depth 1. Called from
 * the Beat FX manager and the echo processor when the effect on/off/depth
 * changes. Uses the ARM flush-to-zero fast FPU paths for the ramp math.
 */
#include "bfx_echo.h"
#include <string.h>
#include "fast_fz.h"
#define fz(x) fast_fz(x)
#define add(a,b) fast_add(a,b)
#define sub(a,b) fast_sub(a,b)
#define mul(a,b) fast_mul(a,b)
static void retarget(EchoRamp *r,float target){for(int k=0;k<2;k++){r->target[k]=target;r->step[k]=mul(sub(target,add(r->current[k],r->step[k])),r->inverse);}r->count=0;r->done=0;}
void echo_control(EchoControl *s,unsigned action){
 switch(action){
 case ECHO_INIT:s->counter=0;s->max_samples=s->rate<<3;break;
 case ECHO_KEEP:s->counter=1;break;
 case ECHO_TIME:s->time_changed=1;break;
 case ECHO_ON:
  for(int k=0;k<2;k++){s->gate.current[k]=0;s->gate.target[k]=1;s->gate.step[k]=mul(1,s->gate.inverse);}s->gate.count=0;s->gate.done=0;
  echo_control(s,ECHO_DEPTH);break;
 case ECHO_OFF:retarget(&s->gate,0);break;
 case ECHO_DEPTH:{
  float dry,wet;
  if(s->depth<0.009765625f){dry=1;wet=0;}
  else if(s->depth<0.75f){dry=1;wet=(s->depth-0.009765625f)*0x1.59d62p+0f;}
  else if(s->depth<0.990234375f){wet=1;dry=(0.990234375f-s->depth)*0x1.0a681p+2f;}
  else{dry=0;wet=1;}
  retarget(&s->dry,dry);retarget(&s->wet,wet);break;}
 }
}
