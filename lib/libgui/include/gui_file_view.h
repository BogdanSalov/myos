#ifndef GUI_FILE_VIEW_H
#define GUI_FILE_VIEW_H
#include <gui_controls.h>
#include <gui_theme.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { GUI_FILE_VIEW_FILE,GUI_FILE_VIEW_DIRECTORY,GUI_FILE_VIEW_DEVICE };
typedef struct {
    const char *name;
    const char *icon_name; /* optional named resource */
    uint64_t size;
    int kind;
} gui_file_view_entry_t;
/* Borrowed model; read is called only for visible rows.
 * The application owns count, offset, selection and file operations.
 * The embedded list is first, so its drag and row hit-test APIs remain usable.
 * Custom event handler is optional; when NULL, standard list events apply.
 * Header is a separate widget to keep body coordinates compatible with
 * drag/drop and existing layouts. Attach both to the same parent. */
typedef struct gui_file_view {
    gui_list_view_t list;
    gui_widget_t header;
    gui_widget_ops_t body_ops;
    void (*read)(void *,int,gui_file_view_entry_t *);
    int (*event)(gui_widget_t *,const gui_event_t *);
    void *data;
    const char *empty_text;
    int size_width, show_directory_size, drop_row, drop_background;
    uint32_t background, foreground, muted, border, surface, accent, folder, file;
} gui_file_view_t;
void gui_file_view_init(gui_file_view_t *,int row_height,int size_width,
                       void (*read)(void *,int,gui_file_view_entry_t *),
                       void (*select_row)(int),void *);
void gui_file_view_update(gui_file_view_t *,int count,int offset,int selected);
void gui_file_view_set_drop(gui_file_view_t *,int row,int background);
void gui_style_file_view(gui_widget_t *,const gui_palette_t *);
#ifdef __cplusplus
}
#endif
#endif
