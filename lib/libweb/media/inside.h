#ifndef WEB_MEDIA_INSIDE_H
#define WEB_MEDIA_INSIDE_H
/* Between the files of media/. One mutex for everything of a player, one
 * condition that is broadcast at every change. Times inside are microseconds. */
#include "media.h"
#include <audio_stream.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
#include <pthread.h>

#define PARTS 8
#define SLOTS 5
#define SOUND_RATE 48000
#define NEVER INT64_MIN
enum { PICTURE, SOUND, KINDS };
typedef struct { AVPacket *p; int64_t pts,dts,end; uint32_t run; uint16_t config; uint8_t key,part; } packet_t; /* run: packets that came one after another; after a change of it only a key packet can be used */
typedef struct {
    packet_t *v; size_t count,capacity,bytes; AVCodecParameters **configs; size_t config_count,config_capacity;
    int used; /* there is such a stream */
    unsigned seek; int64_t at,at_end; uint32_t run; int placed; /* of the decoder: the seek it works for, dts and end of the last packet taken; placed: it found where to begin */
    int ready,done,starved; /* since the seek: something came out; everything came out; it waits for packets */
    int failed;
} track_t;
typedef struct piece { struct piece *next; size_t n,at; uint8_t first; uint8_t data[]; } piece_t; /* first: another file begins with it */
typedef struct {
    web_media_t *m; int index,used,quit; pthread_t thread; AVFormatContext *f; int stream[KINDS]; uint16_t config[KINDS]; uint32_t run[KINDS]; int64_t last[KINDS]; /* dts */
    piece_t *in,**in_end; int waiting,broken,started; char format[16]; /* waiting: the demuxer asks for more than there is */
    uint8_t *init; size_t init_size,init_capacity,head_size; uint8_t head[16]; uint64_t box_left; int in_init; /* the beginning of a file, to start again with */
    int64_t from,to,offset,group_end; int sequence,sequence_new;
    uint64_t at; int64_t size; /* of a file */
} part_t;
typedef struct { uint32_t *px; size_t capacity; int width,height; int64_t time,end; } picture_t;
struct web_media {
    pthread_mutex_t lock; pthread_cond_t cond; web_media_source_t from; int quit,pieces,opened;
    part_t part[PARTS]; track_t track[KINDS]; pthread_t thread[KINDS]; int decoding[KINDS];
    int paused,running,ended,seeking,finished,error; char message[120]; double speed,volume; int64_t duration,start; /* start: of the file, taken from all its times */
    unsigned seek; int64_t target; int file_seek; /* the demuxer has to go there */
    int64_t clock,clock_at;
    /* pictures */
    picture_t slot[SLOTS]; int shown,queue[SLOTS],queued,filling,turned,width,height,fit_w,fit_h,told_new; unsigned shown_seek; uint32_t pictures,dropped;
    /* sound; written_time: of the end of what the stream has got */
    audio_stream_t *stream; int64_t written_time; unsigned sound_seek; int ready;
};
#define LOCK(m) pthread_mutex_lock(&(m)->lock)
#define UNLOCK(m) pthread_mutex_unlock(&(m)->lock)
#define WAIT(m) pthread_cond_wait(&(m)->cond,&(m)->lock)
void media_wait(web_media_t *,int ms);
/* All below with the lock. */
void media_changed(web_media_t *); /* wakes the threads and tells the page */
void media_update(web_media_t *); /* what the state is now */
void media_fail(web_media_t *,int error,const char *text);
int64_t media_clock(web_media_t *); void media_clock_set(web_media_t *);
/* tracks.c */
void track_clear(track_t *); void track_free(track_t *);
int track_config(track_t *,const AVCodecParameters *);
void track_put(track_t *,AVPacket *,packet_t,int replace); /* takes what the packet refers to; replace: older ones in its place go */
void track_remove(track_t *,int part,int64_t from,int64_t to);
void track_trim(track_t *,int64_t before,size_t most); /* what was played, while there is more than that */
int track_place(track_t *,int64_t target,int anywhere); /* the decoder begins at the key packet before the target; 0: it isn't there */
packet_t *track_next(track_t *); /* NULL: not there yet, or never */
int64_t track_ahead(const track_t *,int64_t time); /* up to where it goes on without a hole */
int track_covers(const track_t *,int64_t time);
int track_ranges(const track_t *,int part,web_media_range_t *,int most);
/* threads */
void *demux_file(void *part); void *demux_pieces(void *part); void *decode_pictures(void *media); void *decode_sound(void *media);
#endif
