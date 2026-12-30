#ifndef AMD_HDP_H
#define AMD_HDP_H
#include <types.h>
typedef struct {
    uint64_t base;
    uint32_t misc, host_path;
    int valid, matches_gmc, flush_invalidates;
    uint64_t flushes, invalidations;
} amd_hdp_t;
#endif
