#ifndef MUSIC_REMOTE_H
#define MUSIC_REMOTE_H

#include <libsys.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Giving orders to the running music player (apps/music): the shell for the media
 * keys, a second start of the player for its files. The player registers the service
 * "music" as its user, so it is that user's player that gets them.
 */

#define MUSIC_SERVICE_NAME "music"
#define MUSIC_PATH_SIZE 1024

enum { MUSIC_SHOW = 1, MUSIC_OPEN, MUSIC_ADD, MUSIC_PLAY_PAUSE, MUSIC_STOP, MUSIC_NEXT, MUSIC_PREVIOUS };

typedef struct {
    uint32_t operation;
    int32_t status;             /* in the answer */
    char path[MUSIC_PATH_SIZE]; /* OPEN (and play), ADD (to the end of the list) */
} music_msg_t;

/* MX_ERR_NOT_FOUND: no player runs. */
mx_status_t music_remote(uint32_t operation, const char *path);

#ifdef __cplusplus
}
#endif

#endif
