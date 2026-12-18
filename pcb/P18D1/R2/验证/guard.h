#ifndef D1R2_GUARD_H
#define D1R2_GUARD_H
#include <stdint.h>
#include <stdbool.h>
// Bench-only eligibility. No real-cell mode and no write path to CE or the charger.
// Call on each fresh read, never restore state across host reset or power cycling.
typedef struct {bool armed, last_request; uint32_t generation;} d1_guard;
typedef struct {
 uint32_t generation;
 bool simulator_fixture, usb_valid, ntc_ok, physical_present, fresh_io, identity_ok,
      current_limit_ok, idle_panel, status_clean, independent_ov_ok, request;
 uint8_t reg04, reg0f;
} d1_sample;
static inline bool d1_check(d1_guard *s,d1_sample a) {
 bool edge=a.request && !s->last_request;
 bool same=a.generation==s->generation;
 s->generation=a.generation;s->last_request=a.request;
 if(!same || !a.simulator_fixture || !a.usb_valid || !a.ntc_ok || !a.physical_present ||
    !a.fresh_io || !a.identity_ok || !a.current_limit_ok || !a.idle_panel ||
    !a.status_clean || !a.independent_ov_ok || a.reg04!=0x20 || (a.reg0f&0xc0)!=0 || !a.request)
    return s->armed=false;
 if(edge)s->armed=true;
 return s->armed;
}
static inline d1_guard d1_boot(void) {return (d1_guard){.last_request=true};}
#endif
