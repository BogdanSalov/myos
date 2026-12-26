#ifndef AUDIO_STREAM_H
#define AUDIO_STREAM_H

#include <audio_service.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Playing samples through audiod:
 *
 *     audio_format_t f = { 44100, 2, AUDIO_SAMPLE_F32, 0 };
 *     audio_stream_t *s;
 *     if(audio_stream_open(&f, "beeper", &s) == MX_OK) {
 *         audio_stream_start(s);
 *         audio_stream_write_all(s, samples, frames);
 *         audio_stream_drain(s);
 *         audio_stream_close(s);
 *     }
 *
 * A program with an event loop writes what fits (audio_stream_write) and waits
 * for more room with audio_stream_arm and its own wait on audio_stream_event.
 * A stream belongs to one thread at a time. When audiod ends, calls return
 * MX_ERR_PEER_CLOSED: close the stream and open a new one.
 */

typedef struct audio_stream audio_stream_t;

mx_status_t audio_stream_open(const audio_format_t *format, const char *name, audio_stream_t **out);
void audio_stream_close(audio_stream_t *);

mx_status_t audio_stream_start(audio_stream_t *);
mx_status_t audio_stream_pause(audio_stream_t *);
/* Drops what was written and not heard yet. */
mx_status_t audio_stream_flush(audio_stream_t *);
/* 0..AUDIO_STREAM_VOLUME_MAX, of this stream only. */
mx_status_t audio_stream_set_volume(audio_stream_t *, unsigned volume);

/* Copies the frames that fit now and returns how many. */
uint32_t audio_stream_write(audio_stream_t *, const void *samples, uint32_t frames);
uint32_t audio_stream_room(const audio_stream_t *);
/* Frames since the stream was opened: written, and heard up to now. A flush
 * counts what it drops as heard. */
uint64_t audio_stream_written(const audio_stream_t *);
uint64_t audio_stream_played(const audio_stream_t *);

/* The event to wait on (AUDIO_SIGNAL_ROOM) and the channel (PEER_CLOSED). Arm
 * before each wait, and look at room and played once more after it. */
mx_handle_t audio_stream_event(const audio_stream_t *);
mx_handle_t audio_stream_channel(const audio_stream_t *);
void audio_stream_arm(audio_stream_t *);
/* Until room or played moved. */
mx_status_t audio_stream_wait(audio_stream_t *, mx_duration_t timeout);

mx_status_t audio_stream_write_all(audio_stream_t *, const void *samples, uint32_t frames);
/* Until everything written was heard (the stream is started). */
mx_status_t audio_stream_drain(audio_stream_t *);

#ifdef __cplusplus
}
#endif

#endif
