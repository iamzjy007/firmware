#include "main/bank_plan.h"
// Freestanding host test. The active block and the block GDMA is already
// consuming when the ISR starts must have valid tags. Neither may be stale.
__declspec(dllexport) int exercise(int skip) {
    unsigned tags[BANKS]={44,44,44,44};
    tags[bank_for(0)]=0;
    tags[bank_for(1)]=1;
    tags[bank_for(25)]=25;
    for(unsigned k=0;k<4096*44;k++){
        unsigned b=k%44, n=(b+1)%44, copy=refill_after(b);
        if(tags[bank_for(b)]!=b || tags[bank_for(n)]!=n) return 1;
        if(b==24 || b==43) {
            if(copy!=NO_COPY || tags[bank_for(n+1)]!=n+1) return 2;
            continue;
        }
        if(copy>=44 || bank_for(copy)==bank_for(n) || bank_for(copy)>=2) return 3;
        if((int)k!=skip) tags[bank_for(copy)]=copy;
    }
    return 0;
}
