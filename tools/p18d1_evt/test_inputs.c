#include "board_input.h"
#ifdef _WIN32
__declspec(dllexport)
#endif
int check_inputs(void) {
    static const unsigned map[6]={1,4,16,64,8,2};
    for (unsigned i=0;i<65536;i++) {
        for(int k6=0;k6<2;k6++){
            unsigned expect=k6?32:0;
            if (p18_levels(i,k6,0)!=expect) return 1;
            for(unsigned b=0;b<6;b++) if(i&(1u<<b)) expect|=map[b];
            if (p18_levels(i,k6,1)!=expect) return 2;
        }
    }
    for(unsigned i=0;i<7;i++) {
        P18Keys k={0};
        unsigned u=i<6?1u<<i:0;
        for(unsigned j=0;j<5;j++) if(p18_press(&k,u,i==6,1,1)) return 3;
        for(unsigned j=0;j<3;j++) if(p18_press(&k,0,0,1,1)) return 4;
        for(unsigned j=0;j<30;j++){
            unsigned press=p18_press(&k,u,i==6,1,1);
            if (press!=(j==2?(i<6?map[i]:32):0)) return 5;
        }
        for(unsigned j=0;j<3;j++) p18_press(&k,0,0,1,1);
        p18_press(&k,0,0,1,0);
        for(unsigned j=0;j<5;j++) if (p18_press(&k,u,i==6,1,1)) return 6;
    }
    P18Keys chord={0};
    for(int j=0;j<3;j++) p18_press(&chord,0,0,1,1);
    p18_press(&chord,3,0,1,1);
    for(int j=0;j<5;j++) if (p18_press(&chord,1,0,1,1)) return 7;
    P18Monitor m={0};
    if (p18_observe_e(&m,0,0,0,1,1)) return 8;
    if (!(p18_observe_e(&m,0,0,0,1,0)&P18_NO_SAMPLE)) return 9;
    if (!(p18_observe_e(&m,0,0,0,1,1)&P18_FAULT_HISTORY)) return 10;
    for(unsigned i=1;i<16;i++){
        m=(P18Monitor){0};
        if (!(p18_observe_e(&m,(i&1)?64:0,(i&2)?16384:0,(i>>2)&1,!(i&8),1)&P18_CHARGE_SIGNAL)) return 11;
    }
    for(unsigned i=0;i<16;i++) {
        unsigned mask=1u<<i;
        m=(P18Monitor){0};
        if (!!(p18_observe_e(&m,mask,0,0,1,1)&P18_PANEL_SIGNAL)!=!!(mask&0x1b00)) return 12;
        m=(P18Monitor){0};
        if (!!(p18_observe_e(&m,0,mask,0,1,1)&P18_PANEL_SIGNAL)!=!!(mask&0x81bd)) return 13;
    }
    return 0;
}
