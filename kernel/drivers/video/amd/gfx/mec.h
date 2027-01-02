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
    uint32_t saved_doorbell[3]; /* range lower, range upper, CP_PQ_STATUS */
    unsigned programmed, pipe, queue;
    uint32_t saved_aperture, doorbell_index;
    volatile void *doorbell_mmio;
    int doorbell_requested, aperture_changed, doorbells_changed;
    int ready,attempted,active,inflight;
    enum amd_hw_status start_result;
} amd_mec_queue_t;
#endif
