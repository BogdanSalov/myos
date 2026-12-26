#ifndef MYOS_PCM_H
#define MYOS_PCM_H

#include <types.h>

/* Raw signed 16-bit LE, one writer. New opens default to 48 kHz stereo.
 * Set format before writing. Drain queued audio before closing the device. */
#define PCM_SET_FORMAT 0x504301U
#define PCM_DRAIN      0x504302U
typedef struct {
    uint32_t rate;
    uint32_t channels;
} pcm_format_t;

/* The volume of everything played, kept while no stream is open. It applies
 * to data written from then on (up to 0.4 s are queued). Works on any open of
 * the device; O_RDONLY opens take no stream, so they succeed while it plays */
#define PCM_GET_VOLUME 0x504303U
#define PCM_SET_VOLUME 0x504304U
#define PCM_VOLUME_MAX 100U
typedef struct {
    uint32_t volume;            /* 0..PCM_VOLUME_MAX */
    uint32_t muted;             /* 0 or 1; the volume is kept */
} pcm_volume_t;
#define PCM_DEVICE "/dev/pcm0"
#define PCM_FRAME_BYTES 4U

#endif
