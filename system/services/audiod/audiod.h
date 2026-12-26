#ifndef AUDIOD_H
#define AUDIOD_H

#include <audio_service.h>
#include <pcm.h>
#include <stdint.h>

/*
 * audiod, the mixer of all sound (protocol: lib/libaudio/include/audio_service.h).
 * One thread and one mx_waitset loop:
 *
 *   audiod.c    the loop, connections and their requests
 *   stream.c    streams: the ring shared with the client, fades, mixing into a block
 *   resample.c  sample rate conversion
 *   output.c    the sound device (/dev/pcm0): opened while something plays
 */

#define MIX_FRAMES 1024         /* one period of the device */
#define MIX_CHANNELS 2

/* --- resample.c --- */
typedef struct resampler resampler_t;
/* NULL: out of memory. Everything is interleaved stereo. */
resampler_t *resampler_create(unsigned in_rate, unsigned out_rate);
void resampler_destroy(resampler_t *);
void resampler_reset(resampler_t *);
/* Input frames that must be pushed before out frames can be made. */
unsigned resampler_need(const resampler_t *, unsigned out);
/* Room for frames more input frames, to be filled before resampler_run. */
float *resampler_push(resampler_t *, unsigned frames);
void resampler_run(resampler_t *, float *out, unsigned frames);
/* The most resampler_need can ask for one block of MIX_FRAMES. */
#define RESAMPLER_MAX_RATIO (AUDIO_RATE_MAX / 44100 + 1)

/* --- output.c --- */
/* Opens the device if needed, for a stream of this rate. sole: nothing else
 * plays, so the device may change its rate. */
mx_status_t output_start(unsigned rate, int sole);
void output_stop(void);
/* 0: the device is closed. */
unsigned output_rate(void);
mx_handle_t output_handle(void);        /* WRITABLE: a block fits */
mx_status_t output_write(const float *block);       /* MIX_FRAMES stereo frames */
unsigned output_queued(void);           /* frames not heard yet */
mx_status_t output_volume(unsigned long request, pcm_volume_t *volume);

/* --- stream.c --- */
#define STREAMS_MAX 16

typedef struct stream stream_t;
extern stream_t *streams[STREAMS_MAX];

/* handles: what the client gets (channel, VMO, event). */
mx_status_t stream_open(const audio_request_t *request, audio_reply_t *reply, mx_handle_t handles[3]);
void stream_close(int i);
mx_handle_t stream_channel(int i);
/* The next request of the client; 0: close the stream. */
int stream_serve(int i);
unsigned streams_playing(void);
/* Whether any stream still needs blocks (a paused one until it faded out). */
int streams_active(void);
void streams_mix(float *block);
/* After the block went to the device. */
void streams_update(void);
/* The device is gone: the clients see their channels close. */
void streams_fail(void);

#endif
