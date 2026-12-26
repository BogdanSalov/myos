#ifndef AUDIO_SERVICE_H
#define AUDIO_SERVICE_H

#include <libsys.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The protocol of audiod (system/services/audiod, service "audio") and the
 * calls for the system's volume. Programs that play sound use audio_stream.h.
 *
 * audiod mixes any number of streams into the one sound device. It never opens
 * files and knows no file formats: a program decodes in its own process, with
 * its own rights (lib/libmedia), and gives audiod samples through shared memory.
 *
 * Over the connection from the registry: audio_request_t, answered with
 * audio_reply_t. AUDIO_OPEN_STREAM's answer has three handles: the stream's
 * channel, the VMO with the ring and an event. The stream lives until its
 * channel is closed; the connection is not needed for it.
 */

#define AUDIO_SERVICE_NAME "audio"
#define AUDIO_PROTOCOL_VERSION 4
#define AUDIO_VOLUME_MAX 100
#define AUDIO_NAME_SIZE 32

enum { AUDIO_STATUS = 1, AUDIO_SET_VOLUME, AUDIO_OPEN_STREAM };
enum { AUDIO_SAMPLE_S16 = 1, AUDIO_SAMPLE_F32 };    /* little-endian, interleaved */

#define AUDIO_RATE_MIN 4000
#define AUDIO_RATE_MAX 192000

typedef struct {
    uint32_t rate;              /* AUDIO_RATE_MIN..MAX: audiod converts it */
    uint32_t channels;          /* 1 or 2 */
    uint32_t sample;            /* AUDIO_SAMPLE_* */
    uint32_t frames;            /* size of the ring; 0: a quarter of a second */
} audio_format_t;

typedef struct {
    uint32_t version;
    uint32_t operation;
    int32_t volume;             /* AUDIO_SET_VOLUME: 0..AUDIO_VOLUME_MAX */
    uint32_t muted;             /* and 0 or 1 */
    audio_format_t format;      /* AUDIO_OPEN_STREAM */
    char name[AUDIO_NAME_SIZE]; /* and who plays */
} audio_request_t;

typedef struct {
    uint32_t version;
    uint32_t operation;
    int32_t status;
    int32_t volume;             /* of the sound device; -1: there is none */
    uint32_t muted;             /* the volume is kept while muted */
    uint32_t streams;           /* playing now, of all programs */
    uint32_t device_rate;       /* 0: the device is not in use */
    uint32_t frames;            /* AUDIO_OPEN_STREAM: size of the ring */
} audio_reply_t;

/* --- A stream ------------------------------------------------------------
 * Requests over its channel; each is answered with the same operation and
 * status. A new stream is paused. PAUSE and FLUSH fade out first, so nothing
 * clicks; FLUSH answers when the ring is empty, the client does not write
 * meanwhile. */
enum { AUDIO_STREAM_START = 1, AUDIO_STREAM_PAUSE, AUDIO_STREAM_FLUSH, AUDIO_STREAM_VOLUME };
#define AUDIO_STREAM_VOLUME_MAX 1000

typedef struct {
    uint32_t operation;
    int32_t status;
    uint32_t value;             /* AUDIO_STREAM_VOLUME: 0..AUDIO_STREAM_VOLUME_MAX */
    uint32_t reserved;
} audio_stream_msg_t;

/* The start of the VMO; the ring begins at AUDIO_RING_DATA. All counts are
 * frames since the stream was opened, a frame's place is count % frames. Each
 * side writes only its own part and does not trust the other's. */
#define AUDIO_RING_DATA 4096
#define AUDIO_SIGNAL_ROOM MX_SIGNAL_USER(0)     /* the event: read or played moved */

typedef struct {
    __attribute__((aligned(64))) uint64_t written;  /* the client's */
    uint32_t waiting;                   /* set before it sleeps; audiod clears it and signals */
    __attribute__((aligned(64))) uint64_t read;     /* audiod's: taken out of the ring */
    uint64_t played;                    /* heard */
    uint32_t underruns;                 /* times a started stream had too little */
} audio_ring_t;

mx_status_t audio_connect(mx_handle_t *channel);
mx_status_t audio_get_status(mx_handle_t channel, audio_reply_t *reply);
/* The volume of everything played, for all programs. */
mx_status_t audio_set_volume(mx_handle_t channel, int volume, int muted, audio_reply_t *reply);

#ifdef __cplusplus
}
#endif

#endif
