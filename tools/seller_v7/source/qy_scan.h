// P18D1, S3 only. Units are panel rows and APB ticks, not PSRAM alignment rows.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

enum {
    QY_WIDTH = 1872, QY_ROWS = 1404, QY_BYTES = 468, QY_PAD = 2,
    QY_STRIDE = 470, QY_BANK = 32, QY_FIRST = 800, QY_SECOND = 604,
    QY_CYCLES = 276, QY_MAX_PHASES = 255, QY_ACTIVE_BYTES = QY_BYTES * QY_ROWS
};

typedef struct {
    unsigned first, rows, lead, trail, pattern, loops;
} QyPart;

// The extra leading LCD sync line in part 2 has no gate clock or image data.
// CKV must be held low at the seam. Qualify this gap on a scope before HV.
static inline QyPart qy_part(unsigned i) {
    return i == 0 ? (QyPart){0, QY_FIRST, 5, 0, 5, 161}
                  : (QyPart){QY_FIRST, QY_SECOND, 0, 12, 88, 7};
}
static inline unsigned qy_block_rows(QyPart part, unsigned block) {
    if (block >= (part.rows + QY_BANK - 1) / QY_BANK) return 0;
    unsigned left = part.rows - block * QY_BANK;
    return left < QY_BANK ? left : QY_BANK;
}
static inline unsigned qy_node_size(unsigned remaining) {
    return remaining > 4092 ? 4092 : remaining;
}
// 276 clocks / (100/3 MHz) = 662.4 APB ticks. Nearest-integer phase accumulator.
static inline unsigned qy_ticks(unsigned row) {
    return ((row + 1) * 3312 + 2) / 5 - (row * 3312 + 2) / 5;
}
static inline bool qy_binary_rows(const uint8_t *diff, const bool *dirty, const uint8_t *mask) {
    if (!diff || !dirty || !mask) return false;
    for (unsigned y = 0; y < QY_ROWS; ++y) {
        if (!dirty[y]) continue;
        const uint8_t *row = diff + y * QY_WIDTH;
        for (unsigned x = 0; x < QY_WIDTH; ++x) {
            uint8_t v = row[x];
            if (v == 0 || v == 0xff || v == 0x0f || v == 0xf0) continue;
            if (mask[x / 4] & (3u << (2 * (x & 3)))) return false;
        }
    }
    return true;
}

// Check the loaded LUT, not the name of a waveform file. The four entries
// are black/white endpoints (row = target, col = reference). Reject any
// second distinct active plane. Keep idle phases and the original ordering.
static inline int qy_plan(const uint8_t *lut, unsigned count, uint8_t *use) {
    if (!lut || !use || !count || count > QY_MAX_PHASES) return -1;
    int active = -1;
    uint8_t first = 0;
    for (unsigned i = 0; i < count; ++i, lut += 64) {
        uint8_t v = (lut[0] & 192) | ((lut[3] & 3) << 4)
                    | ((lut[60] & 192) >> 4) | (lut[63] & 3);
        if ((v & (v >> 1)) & 0x55) return -1;
        use[i] = (v != 0);
        if (!v) continue;
        if (active < 0) { active = (int)i; first = v; }
        else if (first != v) return -1;
    }
    return active;
}

typedef struct { unsigned queued, eof, total; bool fault; } QyProgress;
static inline QyProgress qy_begin(QyPart s) {
    QyProgress x = {0,0,(s.rows + QY_BANK - 1) / QY_BANK,false};
    return x;
}
static inline bool qy_queue(QyProgress *x,unsigned id) {
    if (x->fault || id != x->queued || id >= x->total || id - x->eof >= 2) {
        x->fault = true; return false;
    }
    x->queued++;
    return true;
}
static inline bool qy_eof(QyProgress *x,unsigned id) {
    if (x->fault || x->eof != id || id >= x->queued) {
        x->fault = true; return false;
    }
    x->eof++;
    return true;
}
static inline bool qy_finished(const QyProgress *x, bool lcd_done, bool gate_done) {
    return !x->fault && x->eof == x->total && x->queued == x->total && lcd_done && gate_done;
}


static inline bool qy_bw_pair(const uint8_t *a, const uint8_t *b, size_t n) {
    for (size_t i=0; i<n; ++i) {
        if (((a[i] ^ (a[i]>>1)) | (b[i] ^ (b[i]>>1))) & 0x77) return false;
    }
    return true;
}
