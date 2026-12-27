#ifndef VIDEO_FOLDER_H
#define VIDEO_FOLDER_H

#include <stddef.h>

/* The files beside the one that is played. */

/* Patterns for file dialogs: "*.mkv;*.mp4..." */
extern const char folder_videos[], folder_subtitles[];
int folder_is_subtitles(const char *name);

/* The next video in the folder by name (direction 1) or the one before it (-1);
 * malloc'd, NULL: there is none. */
char *folder_step(const char *path, int direction);
/* The next file with subtitles for this video, named like it: "film.srt",
 * "film.uk.srt" for "film.mkv". index counts from 0. malloc'd, or NULL. */
char *folder_subtitles_for(const char *path, int index);

#endif
