#ifndef WEB_MEDIA_H
#define WEB_MEDIA_H
/* Films and sound of a page: from bytes to pictures, samples and a clock.
 * This is a library of its own, libwebmedia.so, built only when FFmpeg is
 * there (`make ffmpeg`); page/media.c loads it at the first <video> or
 * <audio>, so a page without them costs nothing. The parts:
 *   media.c   what is asked for, the clock, the state, MediaSource
 *   tracks.c  packets in memory: what is buffered, what comes next
 *   demux.c   the threads that take packets out of a file or of pieces
 *   decode.c  the threads for pictures and sound
 * Calls belong to one thread; told() comes from any. Times are seconds. */
#include <stddef.h>
#include <stdint.h>

typedef struct web_media web_media_t;
typedef struct {
    void *ctx;
    void (*told)(void *ctx); /* something changed: look at the state and the picture */
    long (*read)(void *ctx,uint64_t at,void *to,size_t n); /* waits; 0: the end, -1: an error. NULL: the bytes come in pieces, by append() */
    int64_t (*size)(void *ctx); /* waits; -1: unknown */
    void (*stop)(void *ctx); /* from now on the two return at once */
} web_media_source_t;
enum { WEB_MEDIA_NOTHING, WEB_MEDIA_METADATA, WEB_MEDIA_CURRENT, WEB_MEDIA_FUTURE, WEB_MEDIA_ENOUGH }; /* readyState */
enum { WEB_MEDIA_OK, WEB_MEDIA_NETWORK=2, WEB_MEDIA_DECODE=3, WEB_MEDIA_FORMAT=4 }; /* MediaError */
typedef struct {
    double time,duration; /* duration: INFINITY for what never ends, NAN: unknown */
    int width,height,error; uint8_t ready,ended,seeking,has_video,has_audio,complete; /* complete: all of it is read */
    uint32_t pictures,dropped; char message[120];
} web_media_state_t;
typedef struct { double from,to; } web_media_range_t;
typedef struct { const uint32_t *px; int width,height; double time; } web_media_picture_t; /* premultiplied ARGB, no space between the lines */
typedef struct {
    int (*can_play)(const char *type); /* 0: no, 1: maybe, 2: probably */
    web_media_t *(*open)(const web_media_source_t *);
    void (*close)(web_media_t *);
    void (*state)(web_media_t *,web_media_state_t *);
    void (*play)(web_media_t *,int on); void (*seek)(web_media_t *,double to); void (*rate)(web_media_t *,double); void (*volume)(web_media_t *,double); /* 0..1 */
    void (*fit)(web_media_t *,int width,int height); /* it is shown with so many pixels: bigger pictures are made smaller */
    int (*picture)(web_media_t *,web_media_picture_t *); /* the one for now, valid until the next call: 0 none, 1 the same as before, 2 a new one */
    double (*next)(web_media_t *); /* milliseconds to the next picture */
    int (*buffered)(web_media_t *,int part,web_media_range_t *,int most); /* part -1: what all of them have */
    /* MediaSource: each part is a SourceBuffer. */
    int (*add)(web_media_t *,const char *type); void (*drop)(web_media_t *,int part);
    int (*append)(web_media_t *,int part,const void *,size_t); /* -1: no room */
    int (*busy)(web_media_t *,int part); /* 1: not all of it is read yet, -1: it can't be read */
    void (*abort)(web_media_t *,int part); void (*remove)(web_media_t *,int part,double from,double to);
    void (*window)(web_media_t *,int part,double from,double to,double offset,int sequence); double (*offset)(web_media_t *,int part);
    void (*duration)(web_media_t *,double); void (*finish)(web_media_t *,int on); /* endOfStream() */
} web_media_api_t;
const web_media_api_t *web_media_api(void);
#endif
