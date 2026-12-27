#ifndef FILEOPS_H
#define FILEOPS_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Work with files that can take time: whole trees copied, moved, deleted or
 * measured by a thread, so the window of the program goes on answering. */

#define FILEOP_PATH 1024

typedef enum {
    FILEOP_COPY, FILEOP_MOVE, FILEOP_DELETE, FILEOP_MEASURE,
    FILEOP_KINDS                /* From here on: kinds of the program itself. */
} fileop_kind_t;

typedef struct fileop fileop_t;
typedef int (*fileop_step_t)(fileop_t *, const char *path);

struct fileop {
    int kind;
    char *paths;                /* Absolute, each with its 0, an empty one at the end. */
    char dest[FILEOP_PATH];     /* Copy, move: the folder they go to. */
    int replace;                /* A file there with the same name is replaced; else
                                 * the new one gets a free name. */
    pthread_t thread;
    int started;
    /* Written by the thread, read by anybody (atomic). */
    uint64_t bytes;
    unsigned files, folders;
    int finished, cancel;
    /* Results, valid once finished. */
    int error;                  /* errno, 0: all done. ELOOP: a folder into itself. */
    char detail[160];           /* A step can say more here. */
    char error_name[256];       /* What it happened to. */
    char last[256];             /* Name of the last thing put into dest. */
    /* Used by the thread only. */
    fileop_step_t step;
    char *buffer;               /* FILEOP_BUFFER bytes. */
    int cleaning;
};

/* Starts work on a list of paths (copied). -1 and errno on error. */
int fileop_start(fileop_t *, fileop_kind_t, const char *paths, const char *dest, int replace);
/* Whether it was started and fileop_end has not been called. */
int fileop_active(const fileop_t *);
/* Asks it to stop: what is half copied is removed again. */
void fileop_cancel(fileop_t *);
/* 1 when it has finished; the results stay until the next start. */
int fileop_end(fileop_t *);

/* For work of the program's own: step is called in the thread with each path, until one
 * fails. It uses these four, op->buffer, and tells of its progress in bytes, files and folders. */
#define FILEOP_BUFFER (128 * 1024)
int fileop_start_step(fileop_t *, int kind, fileop_step_t step, const char *paths, const char *dest);
/* Remembers the first thing that went wrong (errno) and what it happened to. Returns -1. */
int fileop_fail(fileop_t *, const char *path);
/* Whether the step must stop: that is remembered as its error. */
int fileop_cancelled(fileop_t *, const char *path);
/* All names in a folder, each with its 0, an empty one at the end. malloc'd. */
char *fileop_read_names(const char *path);
/* Removes what this operation made itself and did not finish. */
void fileop_clean_up(fileop_t *, const char *path);

/* dir/name into out: -1 with ENAMETOOLONG. */
int fileop_join(const char *dir, const char *name, char *out, size_t size);
/* A name not used in dir: name itself, else "name (2).txt", "name (3).txt"... */
int fileop_free_name(const char *dir, const char *name, int folder, char *out, size_t size);
/* Bytes of a file name before its extension. */
size_t fileop_stem(const char *name, int folder);
/* Gives from the name to: never replaces anything (EEXIST), and can change
 * only the case of the letters, also where the filesystem ignores it. */
int fileop_rename(const char *from, const char *to);

#ifdef __cplusplus
}
#endif

#endif
