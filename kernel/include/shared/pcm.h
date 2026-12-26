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
 * to data written from then on (up to 0.4 s are queued, see PCM_SET_BUFFER). Works on any open of
 * the device; O_RDONLY opens take no stream, so they succeed while it plays */
#define PCM_GET_VOLUME 0x504303U
#define PCM_SET_VOLUME 0x504304U
#define PCM_VOLUME_MAX 100U
typedef struct {
    uint32_t volume;            /* 0..PCM_VOLUME_MAX */
    uint32_t muted;             /* 0 or 1; the volume is kept */
} pcm_volume_t;

/* The most frames (uint32_t) that wait in the device: less makes pauses and
 * volume changes heard sooner, more survives a busy CPU. Rounded to what the
 * device can do; every open starts with the maximum. A write waits for room
 * (O_NONBLOCK: EAGAIN, or fewer bytes); POLLOUT: a period of 1024 stereo
 * frames fits. */
#define PCM_SET_BUFFER 0x504305U
#define PCM_GET_STATUS 0x504306U
typedef struct {
    uint32_t queued;            /* frames written and not played yet */
    uint32_t underruns;         /* times a write came too late, since the open */
} pcm_status_t;
#define PCM_DEVICE "/dev/pcm0"
#define PCM_FRAME_BYTES 4U

#endif
