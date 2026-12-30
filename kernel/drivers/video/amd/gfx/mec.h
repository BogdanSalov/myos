#ifndef AMD_MEC_H
#define AMD_MEC_H
#include "amd_memory.h"
#include "amd_hw.h"
#define AMD_MEC_RING_DW 1024U
#define AMD_MEC_SAVED 24U
typedef struct {
    amd_bo_t backing;
    uint64_t va,submitted,completed,last_fence;
    uint32_t wptr,saved[AMD_MEC_SAVED],saved_mec,saved_selector,saved_poll;
    unsigned programmed;
    int ready,attempted,active,inflight;
    enum amd_hw_status start_result;
} amd_mec_queue_t;
#endif
