// Windows x64 host-only. Exercise the same buffer sampler and head staging
// code as the RAM build. No peripheral, DMA, clock or cache model.
#include "main/bank_plan.h"
typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef _Bool bool;
#define true 1
#define false 0
#define IRAM_ATTR
#define printf(...) ((void)0)
static void copy_bytes(uint8_t *to, const uint8_t *from, unsigned len) {
    for (unsigned i=0;i<len;i++) to[i]=from[i];
}
#define memcpy copy_bytes
enum { QY_BANK=32, QY_STRIDE=470, QY_ROWS=1404, PHASES=1404 };
static unsigned copies[44];
static unsigned esp_cpu_get_cycle_count(void) { return 0; }
static struct { uint8_t *plane, *ram[BANKS]; } dry;
#include "main/dynamic.inc"
static uint16_t storage[PLANES*PLANE_PITCH/2], banks[BANKS][QY_BANK*QY_STRIDE/2];

static void fill(unsigned b,unsigned f) {
    unsigned i=bank_for(b);
    frames[i]=f;
    uint16_t *src=storage+(f*PLANE_PITCH+b*QY_BANK*QY_STRIDE)/2;
    for (unsigned j=0;j<(b==43?28:32)*QY_STRIDE/2;j++) banks[i][j]=src[j];
}

// Zero denotes clean data. Negative selects a missed head update, stale
// frame tag, or damaged prefix. Positive selects a 1-based row to corrupt.
__declspec(dllexport) int probe(int fault) {
    dry.plane=(uint8_t*)storage;
    for(unsigned i=0;i<BANKS;i++) dry.ram[i]=(uint8_t*)banks[i];
    prepare_planes();
    fill(0,0); fill(1,0); fill(25,0);
    nchecked=checked_seam=checked_tail=stripes=stale=fail_y=0;
    for(unsigned k=0;k<PHASES;k++) {
        pattern=k%PLANES;
        column=k/PLANES;
        for(unsigned b=0;b<44;b++) {
            unsigned i=bank_for(b), next=refill_after(b);
            if(k==1) {
                if(fault>0 && (unsigned)(fault-1)/32==b)
                    banks[i][(fault-1)%32*(QY_STRIDE/2)+column+1]^=1;
                if(fault==-2 && b==25) frames[i]=0;
                if(fault==-3 && b==25) banks[i][0]=1;
            }
            if(!inspect_sram(b)) return stale==1 ? (fail_y?(int)fail_y:-2):-4;
            if(next!=NO_COPY) fill(next,next==1?next_pattern(pattern):pattern);
            if(k==0 && fault==-1 && b==25) continue;
            if(!stage_head(b,next,0)) return -5;
        }
    }
    return nchecked==PHASES*QY_ROWS && checked_seam==PHASES*4 &&
           checked_tail==PHASES*28 && stripes==PHASES*32 && !stale ? 0:-6;
}
