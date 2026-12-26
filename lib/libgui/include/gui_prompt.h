#ifndef GUI_PROMPT_H
#define GUI_PROMPT_H

#include <gui.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A small modal dialog over the program's window: a message, an optional line
 * of text to enter, one or two actions and Cancel. For a question ("Delete
 * this?"), a name ("New folder") or facts to read (no action: only Close).
 *
 *     static const char *named(int button, const char *text, void *data) {
 *         if(button == GUI_PROMPT_CANCEL) return NULL;
 *         return mkdir(text, 0777) < 0 ? strerror(errno) : NULL;
 *     }
 *
 *     gui_prompt_t p = {.title = "New Folder", .message = "Name:",
 *                       .text = "New folder", .accept = "Create"};
 *     gui_prompt_open(win, &p, named, NULL);
 *
 * As with the file dialog, the program passes every event to
 * gui_prompt_event() first and skips the ones it used; one prompt per
 * process. Enter is the accept button (while no other button has the focus),
 * Esc cancels, Tab moves between the field and the buttons. */

enum { GUI_PROMPT_CANCEL, GUI_PROMPT_ACCEPT, GUI_PROMPT_OTHER };

#define GUI_PROMPT_LINES 10

typedef struct {
    const char *title;
    const char *message;    /* Lines separated by '\n', at most GUI_PROMPT_LINES. */
    const char *text;       /* What the field has at first; NULL: no field. */
    int select;             /* Bytes of it selected from the start, 0: all of it. */
    const char *accept;     /* NULL: only a Close button. */
    const char *other;      /* A second action, or NULL. */
    int danger;             /* The accept button is red: it destroys something. */
} gui_prompt_t;

/* text is what the field has (NULL without one). Returns NULL to close the
 * prompt, or what is wrong: the prompt shows it and stays open (cancel always
 * closes). It runs before the prompt closes, so it can't open another one. */
typedef const char *(*gui_prompt_done_t)(int button, const char *text, void *data);

/* The strings of p are copied. Returns -1 with errno set: EBUSY while another
 * prompt is open. */
int gui_prompt_open(gui_window_t *parent, const gui_prompt_t *p,
                    gui_prompt_done_t done, void *data);
/* Returns 1 when the event belonged to the prompt (the program skips it). */
int gui_prompt_event(const gui_event_t *);
int gui_prompt_is_open(void);
/* Other lines in the open prompt, e.g. a result that took time. Its size
 * stays: give gui_prompt_open as many lines. */
void gui_prompt_set_message(const char *message);
/* Closes the prompt without calling its callback. */
void gui_prompt_close(void);

#ifdef __cplusplus
}
#endif

#endif
