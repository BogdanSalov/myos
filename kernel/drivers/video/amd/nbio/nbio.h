#ifndef AMD_NBIO_H
#define AMD_NBIO_H
#include <types.h>

/* NBIO 7.0, segment 2 DWORD offsets, Lucienne/Renoir. */
#define AMD_NBIO_SEG2 0x0d20U
#define AMD_NBIO_MEMSIZE 0x00c3U
typedef struct {
    uint32_t strap, fb_control, doorbell_control, ih_control, ih_range;
    uint8_t revision;
    int valid, fb_read, fb_write, doorbell_enabled;
} amd_nbio_t;
#endif
