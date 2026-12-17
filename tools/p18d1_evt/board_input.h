#pragma once
#include "pins.h"

// Diagnostic decoding only. Values are sampled pin states (port 0 low byte,
// port 1 high byte), never values to send to an expander.
typedef struct {
    unsigned candidate, count, held, armed, source;
} P18Keys;

enum { P18_WAKE_KEY = 1u << 5 };
static inline unsigned p18_levels(unsigned u2, int k6, int bank_valid) {
    unsigned keys = k6 ? P18_WAKE_KEY : 0;
    if (!bank_valid) return keys;
    return keys | ((u2 & P18_U2_K1) ? 1u : 0u) | ((u2 & P18_U2_K2) ? 2u : 0u)
                | ((u2 & P18_U2_K3) ? 4u : 0u) | ((u2 & P18_U2_K4) ? 8u : 0u)
                | ((u2 & P18_U2_K5) ? 16u : 0u) | ((u2 & P18_U2_K7) ? 64u : 0u);
}

// Sample every 5 ms. Require a stable release after startup, wake, switch
// bounce across sources, read failures or a chord. No phantom page turn.
static inline unsigned p18_press(P18Keys *s, unsigned u2, int k6, int bank_valid, int valid) {
    unsigned source = bank_valid ? 2u : 1u;
    if (!valid || source != s->source) *s = (P18Keys){.source=source};
    if (!valid) return 0;
    unsigned v = p18_levels(u2,k6,bank_valid);
    if (v & (v-1u)) {
        *s=(P18Keys){.source=source};
        return 0;
    }
    if (v != s->candidate) { s->candidate=v; s->count=0; }
    if (s->count < 3) ++s->count;
    if (s->count != 3) return 0;
    if (!v) { s->armed=1; s->held=0; return 0; }
    if (!s->armed || s->held) return 0;
    s->held=v;
    s->armed=0;
    return v;
}

// E-assembly observation flags. A zero result has no authorization semantics.
// This library has no control bus, charge setting, GPIO or PMIC writes.
enum {
    P18_NO_SAMPLE=1, P18_CHARGE_SIGNAL=2, P18_PANEL_SIGNAL=4,
    P18_AUDIO_SIGNAL=8, P18_UNEXPECTED_FEEDBACK=16, P18_FAULT_HISTORY=32
};
typedef struct { unsigned latched; } P18Monitor;
static inline unsigned p18_observe_e(P18Monitor *m, unsigned u2, unsigned u17,
                                     int io38, int ce_n, int valid) {
    unsigned f=0;
    if (!valid || u2>65535 || u17>65535 || (unsigned)io38>1 || (unsigned)ce_n>1)
        f=P18_NO_SAMPLE;
    else {
        if (io38 || !ce_n || (u2&P18_U2_AUX_IN) || (u17&P18_U17_CH_SESSION))
            f|=P18_CHARGE_SIGNAL;
        if ((u2 & (P18_U2_OE_REQ | P18_U2_MODE_REQ | P18_U2_PWR_REQ | P18_U2_COM_REQ))
            || (u17 & (P18_U17_VDD_ARM | P18_U17_GL_KICK | P18_U17_CMD_NEG |
                       P18_U17_CMD_POS | P18_U17_CMD_GH | P18_U17_SEQ_KICK |
                       P18_U17_COMMIT_SRC | P18_U17_SCAN_READY)))
            f|=P18_PANEL_SIGNAL;
        if (u2 & P18_U2_AUD_REQ) f|=P18_AUDIO_SIGNAL;
        if ((u2 & P18_U2_PG_SAFE) || (u17 & (P18_U17_GL_OK | P18_U17_EE_OK)))
            f|=P18_UNEXPECTED_FEEDBACK;
    }
    if (m->latched) f|=P18_FAULT_HISTORY;
    m->latched |= f;
    return m->latched;
}
