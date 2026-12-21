#ifndef FRAME_MAP_H
#define FRAME_MAP_H
#include <mm/mm.h>

// One set bit per non-full child word. The PMM lock protects the whole index.
#define MAP_L1 ((BITMAP_LEN + 63) / 64)
#define MAP_L2 ((MAP_L1 + 63) / 64)
#define MAP_L3 ((MAP_L2 + 63) / 64)
typedef struct {
    uint64_t l1[MAP_L1], l2[MAP_L2], l3[MAP_L3];
    uint32_t word, run;
    uint64_t probes;
} frame_index_t;

void frame_update(frame_index_t *idx, uint32_t word, uint32_t value);
int frame_find(frame_index_t *idx, const uint32_t *bits);
int frame_run(frame_index_t *idx, const uint32_t *bits, uint32_t count, uint32_t end);
#endif
