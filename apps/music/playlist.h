#ifndef MUSIC_PLAYLIST_H
#define MUSIC_PLAYLIST_H

#include <libsys.h>
#include <media.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The tracks. The window's thread owns the list; a second thread walks through
 * folders and reads tags, and its results are taken over by playlist_update.
 */

#define PLAYLIST_MAX 5000

typedef struct {
    int id;                     /* never used twice */
    char *path;
    char *title, *artist, *album;       /* title is the file's name until its tags are read */
    int64_t length_ms;          /* 0: unknown */
    unsigned number;            /* on the album */
    int failed;
    uint32_t order;             /* its place when shuffled */
} track_t;

enum { SORT_TITLE = 1, SORT_ARTIST, SORT_ALBUM, SORT_LENGTH, SORT_PATH };

/* wake: an event signaled when playlist_update has something to do. */
int playlist_start(mx_handle_t wake);
/* Nonzero when the list changed. added: the first track that came from the
 * last playlist_add with play set, once; else 0. */
int playlist_update(int *added);
/* Whether folders or tags are being read. */
int playlist_busy(void);

int playlist_count(void);
track_t *playlist_at(int index);        /* NULL: no such row */
int playlist_find(int id);              /* index, -1: none */
int64_t playlist_length(void);          /* ms of all */

/* A music file, a folder with everything in it, or an .m3u list, in the
 * background. play: playlist_update tells the first new track. A file that is in the
 * list already is not added again when it is to be played. */
void playlist_add(const char *path, int play);
void playlist_remove(int index);
void playlist_clear(void);
void playlist_move(int index, int to);
void playlist_sort(int column, int descending);
void playlist_set_info(int index, const media_info_t *info);

/* A new random order that begins with track first (an id, 0: any). */
void playlist_shuffle(int first);
/* The track after (direction 1) or before (-1) index in the order of the list
 * or the shuffled one, over the ends when wrap is set; -1: none. Tracks that
 * failed are passed over. index -1: the first. */
int playlist_step(int index, int direction, int shuffled, int wrap);

/* 0, or -1 with errno. */
int playlist_save(const char *path);

#endif
