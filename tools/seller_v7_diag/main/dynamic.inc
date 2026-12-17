// T8: six synthetic, pre-expanded planes. They are never routed to a panel.
// One complete sweep checks every 16-bit word in every plane at least once.
// The first word is reserved for alignment; payload columns are numbered 0..233.
enum { PLANES=6, COLS=234, SHARD=2*QY_STRIDE,
       PLANE_PITCH=(QY_ROWS*QY_STRIDE+63u)&~63u };
_Static_assert(PHASES%(PLANES*COLS)==0 && QY_BANK==32 && SHARD%4==0,
               "invalid coverage");
static volatile unsigned pattern, column, frames[BANKS], nchecked, checked_seam,
                         checked_tail, stale, fail_y, fail_x, fail_value, fail_expected,
                         stripes, max_work, max_chunk, max_copy_plus_chunk, overruns;
static unsigned next_pattern(unsigned k) {return k+1==PLANES ? 0:k+1;}

static inline uint16_t signal_word(unsigned f,unsigned y,unsigned x) {
    switch(f) {
    case 0: return (uint16_t)(1u<<((x+y)&15));                  // walking one
    case 1: return (uint16_t)~(1u<<((x+y)&15));                // walking zero
    case 2: return (x^y)&1u?0xaaaa:0x5555;                     // alternating pairs
    case 3: return 0;                                         // idle plane
    case 4: return (uint16_t)((y+1)*257u+(x+1)*31u);           // row tag
    default:return (uint16_t)~((y+1)*257u+(x+1)*31u);          // inverse
    }
}
static void prepare_planes(void) {
    for(unsigned f=0;f<PLANES;f++) {
        for(unsigned y=0;y<QY_ROWS;y++) {
            uint16_t *row=(uint16_t *)(dry.plane+f*PLANE_PITCH+y*QY_STRIDE);
            row[0]=0;
            for(unsigned x=0;x<COLS;x++) row[x+1]=signal_word(f,y,x);
        }
    }
}
// Sample the internal DMA bank at EOF before any refill. Every row gets a
// rotating payload word plus the prefix. Seam and tail counts are independent.
static bool IRAM_ATTR inspect_sram(unsigned b) {
    unsigned bank=bank_for(b), f=pattern, x=column;
    if (frames[bank]!=f) { stale++; return false; }
    unsigned y0=b*32, end=b==43?QY_ROWS:y0+32;
    for(unsigned y=y0;y<end;y++){
        const uint16_t *row=(const uint16_t *)(dry.ram[bank]+(y-y0)*QY_STRIDE);
        unsigned expect=signal_word(f,y,x);
        if (row[0]!=0 || row[x+1]!=expect) {
            stale++; fail_y=y+1; fail_x=x; fail_value=row[x+1]; fail_expected=expect;
            return false;
        }
    }
    nchecked+=end-y0;
    if (b==24 || b==25) checked_seam+=2;  // rows 799,800 and 801,802
    if (b==43) checked_tail+=28;
    return true;
}
// After EOF 0 or 25, its dedicated SRAM bank can be refilled for the next
// phase. Copy two rows per callback for 16 callbacks. Neither final EOF copies.
static inline bool stage_head(unsigned b,unsigned next,unsigned since){
    unsigned head=b<25?0:25, index=b-head;
    unsigned extra=0;
    if(index<16){
        unsigned slot=bank_for(head),future=next_pattern(pattern);
        unsigned offset=index*SHARD;
        unsigned t=esp_cpu_get_cycle_count();
        memcpy(dry.ram[slot]+offset,dry.plane+future*PLANE_PITCH+head*32*QY_STRIDE+offset,SHARD);
        extra=esp_cpu_get_cycle_count()-t;
        if(extra>max_chunk) max_chunk=extra;
        stripes++;
        if(index==15) frames[slot]=future;
    }
    unsigned sum=extra+(next==NO_COPY?0:copies[next]);
    if(sum>max_copy_plus_chunk) max_copy_plus_chunk=sum;
    if(sum>45120) overruns++;
    unsigned work=esp_cpu_get_cycle_count()-since;
    if(work>max_work) max_work=work;
    return work<62630;
}
static void report_payload(void) {
    printf("QY,patterns=%u,checked_words=%u,rows799_802=%u,last28=%u,stale=%u,shards=%u\n",
           PLANES,nchecked,checked_seam,checked_tail,stale,stripes);
    printf("QY,max_shard_ticks=%u,max_copy_sum=%u,copy_sum_over=%u,max_callback_ticks=%u\n",
           max_chunk,max_copy_plus_chunk,overruns,max_work);
    if(stale) printf("QY,bad_y=%u,bad_x=%u,value=%u,expected=%u\n",fail_y,fail_x,fail_value,fail_expected);
}
