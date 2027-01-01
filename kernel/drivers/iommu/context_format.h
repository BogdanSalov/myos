#ifndef MYOS_IOMMU_CONTEXT_FORMAT_H
#define MYOS_IOMMU_CONTEXT_FORMAT_H
#include <types.h>
/* AMD v1 DTE word 0: V=TV=1 is essential. V=0 means bypass, not block.
 * Mode 0 plus IR=IW=0 denies DMA when root=0. VT-d P=0 denies DMA.
 * These encodings are not interrupt-remapping entries. */
static inline uint64_t amd_v1_context_word0(uint64_t root){
    return root?root|(4ULL<<9)|(3ULL<<61)|3ULL:3ULL;
}
static inline uint64_t vtd_sl_context_word0(uint64_t root){
    return root?root|1ULL:0;
}
static inline uint64_t vtd_sl_context_word1(uint64_t root,unsigned did){
    return root?((uint64_t)did<<8)|2ULL:0;
}
#endif
