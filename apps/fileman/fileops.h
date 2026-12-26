#ifndef FILEOPS_H
#define FILEOPS_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

/* The work of the file manager that can take time: whole trees copied, moved,
 * deleted or measured by a thread, so the window goes on answering. */

#define FILEOP_PATH 1024

typedef enum {
    FILEOP_COPY, FILEOP_MOVE, FILEOP_DELETE, FILEOP_MEASURE,
    FILEOP_ZIP, FILEOP_TAR, FILEOP_TARGZ, FILEOP_TARZST,
    FILEOP_GZIP, FILEOP_ZSTD, FILEOP_TARXZ, FILEOP_TARBZ2,
    FILEOP_7Z, FILEOP_XZ, FILEOP_BZIP2, FILEOP_EXTRACT
} fileop_kind_t;

/* Which filename suffix is supported for extraction (case insensitive). */
int fileop_is_archive(const char *name);

typedef struct {
    fileop_kind_t kind;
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
    char detail[160];           /* Optional codec diagnostic. */
    char error_name[256];       /* What it happened to. */
    char last[256];             /* Name of the last thing put into dest. */
    /* Used by the thread only. */
    char *buffer;
    int cleaning;
} fileop_t;

/* Starts work on a list of paths (copied). -1 and errno on error. */
int fileop_start(fileop_t *, fileop_kind_t, const char *paths, const char *dest, int replace);
/* Whether it was started and fileop_end has not been called. */
int fileop_active(const fileop_t *);
/* Asks it to stop: what is half copied is removed again. */
void fileop_cancel(fileop_t *);
/* 1 when it has finished; the results stay until the next start. */
int fileop_end(fileop_t *);

/* dir/name into out: -1 with ENAMETOOLONG. */
int fileop_join(const char *dir, const char *name, char *out, size_t size);
/* A name not used in dir: name itself, else "name (2).txt", "name (3).txt"... */
int fileop_free_name(const char *dir, const char *name, int folder, char *out, size_t size);
/* Bytes of a file name before its extension. */
size_t fileop_stem(const char *name, int folder);
/* Gives from the name to: never replaces anything (EEXIST), and can change
 * only the case of the letters, also where the filesystem ignores it. */
int fileop_rename(const char *from, const char *to);

#endif
