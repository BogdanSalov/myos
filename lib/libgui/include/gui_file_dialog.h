#ifndef GUI_FILE_DIALOG_H
#define GUI_FILE_DIALOG_H

#include <gui.h>

#ifdef __cplusplus
extern "C" {
#endif

/* File dialogs: Open, Save As and Select Folder in a modal window over the
 * program's window (gui_create_dialog: the compositor keeps it above its
 * parent and gives the parent no input while it is open).
 *
 *     static const gui_file_filter_t filters[] = {
 *         {"Text files", "*.txt;*.md;*.c;*.h"},
 *         {"All files", "*"},
 *     };
 *     static void chosen(const char *path, void *data) {
 *         if(path) load(path);              // NULL: cancelled
 *     }
 *
 *     gui_file_dialog_t d = {.mode = GUI_FILE_OPEN, .path = current_file,
 *                            .filters = filters, .filter_count = 2};
 *     gui_file_dialog_open(win, &d, chosen, NULL);
 *
 * The program passes every event to gui_file_dialog_event() first (before
 * gui_menubar_event or gui_menu_event) and skips the ones it used. The
 * dialog draws itself; mount and directory changes wake gui_event/
 * gui_wait_sources when the underlying object supports notifications. The
 * program's loop goes on as usual (redraws, resizes
 * of its own window). One dialog per process. The callback runs after the
 * dialog has closed, so it may open another one.
 *
 * The dialog: a folder field at the top (type a path, Enter goes there) with
 * an Up button, places on the left (the root, the home directory, its Desktop and Documents, /tmp and
 * the disks in /mnt), the folder's entries (folders first) with their sizes,
 * a name field, a type list made of the filters and the Open/Save and Cancel
 * buttons. Mouse: a click selects, a double click opens a folder or chooses
 * a file, the wheel scrolls. Keys: arrows, PgUp/PgDn, Home/End and the first
 * letter of a name move in the list (Up/Down also from the name field),
 * Alt+Left/Right navigate the folder history,
 * Enter opens or chooses, Backspace or Alt+Up goes up, F5 reads the folder
 * again, Esc cancels.
 *
 * Open: the chosen file must exist; a typed name is a path (absolute, or in
 * the folder shown); a typed folder is opened. Save As: the folder must
 * exist; a name without an extension gets the one of the chosen type
 * ("*.txt" -> ".txt"); an existing file is replaced only after a second
 * Save. Select Folder: only folders are listed; the selected one, else the
 * one shown, is chosen. Paths given to the callback are absolute, without
 * "." or ".." parts. */

enum { GUI_FILE_OPEN, GUI_FILE_SAVE, GUI_FILE_FOLDER };

typedef struct {
    const char *name;     /* "Text files"; shown with its patterns. */
    const char *patterns; /* ';' separated, '*' and '?', any case: "*.txt;*.md". */
} gui_file_filter_t;

typedef struct {
    int mode;                         /* GUI_FILE_OPEN / SAVE / FOLDER. */
    const char *title;                /* NULL: "Open", "Save As", "Select Folder". */
    /* Where to start: a folder, or a file (its folder; Save: its name goes in
     * the name field). NULL or "": the folder of the last dialog of the
     * process, else the current directory. */
    const char *path;
    const char *name;                 /* Save: suggested name when path is a folder. */
    const gui_file_filter_t *filters; /* None: every file is listed. */
    int filter_count;
    int filter;                       /* The type chosen at first. */
    const char *accept;               /* Label of the accept button; NULL: by mode. */
} gui_file_dialog_t;

/* path is NULL when the dialog was cancelled; it is valid during the call. */
typedef void (*gui_file_dialog_done_t)(const char *path, void *data);

/* Opens the dialog over parent (the strings of d are copied). Returns -1
 * with errno set: EBUSY while another dialog is open. */
int gui_file_dialog_open(gui_window_t *parent, const gui_file_dialog_t *d,
                         gui_file_dialog_done_t done, void *data);
/* Returns 1 when the event belonged to the dialog (the program skips it). */
int gui_file_dialog_event(const gui_event_t *);
int gui_file_dialog_is_open(void);
/* Same dialog with automatic dispatch in gui_event(); consumed events
 * become GUI_NONE. No gui_file_dialog_event call is needed. */
int gui_file_dialog_open_auto(gui_window_t *, const gui_file_dialog_t *,
                              gui_file_dialog_done_t, void *data);
/* Convenience constructors using automatic dispatch. */
int gui_open_file(gui_window_t *, const char *path, const gui_file_filter_t *, int count,
                  gui_file_dialog_done_t, void *data);
int gui_save_file(gui_window_t *, const char *path, const char *name,
                  const gui_file_filter_t *, int count, gui_file_dialog_done_t, void *data);
int gui_select_folder(gui_window_t *, const char *path, gui_file_dialog_done_t, void *data);
/* Closes the dialog without calling its callback. Destroying the parent
 * through gui_destroy also closes the dialog. */
void gui_file_dialog_close(void);

#ifdef __cplusplus
}
#endif

#endif
