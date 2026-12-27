#ifndef ARCHIVES_H
#define ARCHIVES_H

#include <fileops.h>

/* The archives of the file manager (libarchive): work like the others of fileops.h,
 * cancelled, watched and ended the same way. fileop_t.kind is one of these. */
typedef enum {
    ARCHIVE_ZIP = FILEOP_KINDS, ARCHIVE_TAR, ARCHIVE_TARGZ, ARCHIVE_TARZST,
    ARCHIVE_GZIP, ARCHIVE_ZSTD, ARCHIVE_TARXZ, ARCHIVE_TARBZ2,
    ARCHIVE_7Z, ARCHIVE_XZ, ARCHIVE_BZIP2, ARCHIVE_EXTRACT
} archive_kind_t;

/* Makes an archive of each path in dest, or unpacks each there. As fileop_start. */
int archives_start(fileop_t *, archive_kind_t, const char *paths, const char *dest);
/* Whether a file with this name can be unpacked (case insensitive). */
int archives_match(const char *name);

#endif
