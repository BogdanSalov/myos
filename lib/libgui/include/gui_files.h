#ifndef GUI_FILES_H
#define GUI_FILES_H

#include <gui_renderer.h>
#include <libsys.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* What the file dialogs and the file manager show alike: places to start
 * from, with the mounted disks, and sizes of files. */

#define GUI_FILES_PLACES 24

typedef struct {
    char label[64];
    char path[128];
    int disk;       /* Drawn as a disk, not as a folder. */
} gui_files_place_t;

/* The root, the home directory with its Desktop and Documents, /tmp, then
 * every mounted disk. Returns how many. */
int gui_files_places(gui_files_place_t *out, int max);
/* From now on event gets set (MX_SIGNAL_SIGNALED, MX_SIGNAL_USER*) whenever a disk is
 * mounted or unmounted, and the places are to be asked for again. */
mx_status_t gui_files_watch_mounts(mx_handle_t event, mx_signals_t set);
/* A row of a list of places: picture and label. */
void gui_files_paint_place(gui_renderer_t *, gui_rect_t row, const gui_files_place_t *);

/* "512 B", "1.5 KB", "640 KB", "2.3 GB": rounded to the nearest. */
void gui_files_format_size(uint64_t bytes, char *out, size_t size);

#ifdef __cplusplus
}
#endif

#endif
