#include "frame_map.h"

static int update(uint64_t *level, unsigned bit, int set) {
    uint64_t *word = &level[bit / 64];
    uint64_t mask = 1ULL << (bit % 64);
    uint64_t old = *word;
    *word = set ? old | mask : old & ~mask;
    return !old != !*word;
}

void frame_update(frame_index_t *idx, uint32_t word, uint32_t value) {
    int free = value != (uint32_t)-1;
    if(update(idx->l1, word, free) && update(idx->l2, word / 64, free))
        update(idx->l3, word / 4096, free);
}

static unsigned child(const uint64_t *level, unsigned i) {
    return i * 64 + __builtin_ctzll(level[i]);
}

// Unusable pages and padding in the last word always have their bits set.
int frame_find(frame_index_t *idx, const uint32_t *bits) {
    unsigned word = idx->word;
    idx->probes++;
    if(!~bits[word]) {
        unsigned i = 0;
        while(i < MAP_L3 && !idx->l3[i])
            i++;
        if(i == MAP_L3)
            return -1;
        word = child(idx->l1, child(idx->l2, child(idx->l3, i)));
        idx->word = word;
        idx->probes++;
    }
    return word * 32 + __builtin_ctz(~bits[word]);
}

static int scan(frame_index_t *idx, const uint32_t *bits, unsigned i,
                unsigned end, unsigned count) {
    unsigned run = 0;
    while(i < end) {
        idx->probes++;
        unsigned shift = i % 32;
        unsigned used = bits[i / 32] >> shift;
        unsigned span = 32 - shift;
        if(span > end - i)
            span = end - i;
        if(used & 1) {
            unsigned skip = ~used ? (unsigned)__builtin_ctz(~used) : span;
            i += skip;
            run = 0;
        } else {
            unsigned n = used ? (unsigned)__builtin_ctz(used) : span;
            if(n > span)
                n = span;
            run += n;
            i += n;
            if(run >= count)
                return i - run;
        }
    }
    return -1;
}

int frame_run(frame_index_t *idx, const uint32_t *bits, uint32_t count, uint32_t end) {
    if(!count || count >= end)
        return -1;
    unsigned start = idx->run && idx->run <= end - count ? idx->run : 1;
    int first = scan(idx, bits, start, end, count);
    // Include runs straddling the cursor.
    if(first < 0 && start > 1)
        first = scan(idx, bits, 1, start + count - 1, count);
    if(first >= 0)
        idx->run = first + count;
    return first;
}
