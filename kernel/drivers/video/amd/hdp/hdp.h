#ifndef AMD_HDP_H
#define AMD_HDP_H
#include <types.h>
typedef struct {
    uint64_t base;
    uint32_t misc, host_path;
    int valid, matches_gmc, flush_invalidates;
} amd_hdp_t;
#endif
