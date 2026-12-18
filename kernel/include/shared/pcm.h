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
#define PCM_DEVICE "/dev/pcm0"
#define PCM_FRAME_BYTES 4U

#endif
