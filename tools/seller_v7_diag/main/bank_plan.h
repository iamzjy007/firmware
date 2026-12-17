#pragma once
// Blocks 0 and 25 use dedicated SRAM. Dynamic builds restage after EOF.
// Other blocks alternate in the two streaming buffers, restarting at each head.
enum { RESIDENT_A=2, RESIDENT_B=3, BANKS=4, NO_COPY=44 };
static inline unsigned bank_for(unsigned b) {
    if (b==0) return RESIDENT_A;
    if (b==25) return RESIDENT_B;
    return b<25 ? (b-1)&1u : (b-26)&1u;
}
// Don't copy on either final EOF. The next segment's head is already
// resident, so the penultimate EOF can prepare its second block.
static inline unsigned refill_after(unsigned b) {
    if (b==24 || b==43) return NO_COPY;
    if (b==23) return 26;
    if (b==42) return 1;
    return b+2;
}
