#include "guard.h"
#include <assert.h>
#include <stdio.h>
int main(void){
 d1_sample a={7,true,true,true,true,true,true,true,true,true,true,false,0x20,0};
 for(int r=0;r<256;r++)for(int f=0;f<256;f++){
  d1_guard s=d1_boot();d1_sample x=a;x.reg04=r;x.reg0f=f;
  assert(!d1_check(&s,x));x.request=true;
  assert(d1_check(&s,x)==(r==32&&f<64));
 }
 for(int n=0;n<14;n++){
  d1_guard s=d1_boot();a.request=false;assert(!d1_check(&s,a));
  a.request=true;assert(d1_check(&s,a));d1_sample x=a;
  switch(n){
  case 0:x.simulator_fixture=false;break;case 1:x.usb_valid=false;break;case 2:x.ntc_ok=false;break;
  case 3:x.physical_present=false;break;case 4:x.fresh_io=false;break;case 5:x.identity_ok=false;break;
  case 6:x.current_limit_ok=false;break;case 7:x.idle_panel=false;break;case 8:x.status_clean=false;break;
  case 9:x.independent_ov_ok=false;break;case 10:x.reg04=0x58;break;case 11:x.generation++;break;
  case 12:s=d1_boot();break;case 13:x.reg0f=0x40;break;}
  assert(!d1_check(&s,x));assert(!d1_check(&s,a));assert(!d1_check(&s,a));
  a.request=false;assert(!d1_check(&s,a));a.request=true;assert(d1_check(&s,a));
 }
 puts("PASS 65536 register pairs, 14 revoke/re-arm traces. Host only.");
}
