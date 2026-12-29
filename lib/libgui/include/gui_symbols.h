#ifndef GUI_SYMBOLS_H
#define GUI_SYMBOLS_H

#include <gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The symbols of players and tool bars, and a button that shows one. */

typedef enum {
    GUI_SYMBOL_PLAY, GUI_SYMBOL_PAUSE, GUI_SYMBOL_STOP, GUI_SYMBOL_PREVIOUS, GUI_SYMBOL_NEXT,
    GUI_SYMBOL_SHUFFLE, GUI_SYMBOL_REPEAT, GUI_SYMBOL_REPEAT_ONE, GUI_SYMBOL_VOLUME, GUI_SYMBOL_MUTE,
    GUI_SYMBOL_NOTE, GUI_SYMBOL_DISC, GUI_SYMBOL_FULLSCREEN, GUI_SYMBOL_WINDOW, GUI_SYMBOL_SUBTITLES,
    GUI_SYMBOL_BACK, GUI_SYMBOL_FORWARD, GUI_SYMBOL_UP, GUI_SYMBOL_PLUS,
    GUI_SYMBOL_SEARCH, GUI_SYMBOL_FOLDER, GUI_SYMBOL_FILE, GUI_SYMBOL_DELETE,
    GUI_SYMBOL_SAVE, GUI_SYMBOL_CHECK, GUI_SYMBOL_CLOSE, GUI_SYMBOL_SETTINGS
} gui_symbol_t;

/* Smooth edges, unlike what the renderer draws; size x size at x, y. */
void gui_symbol_draw(gui_renderer_t *, gui_symbol_t, int x, int y, int size, uint32_t color);

typedef struct {
    gui_widget_t widget;
    gui_symbol_t symbol;
    int size;
    int primary;                /* on a colored disc */
    int on;                     /* a switch that is on */
    uint32_t accent;            /* the color of both */
    const char *hint;           /* what it does, for a status line */
    void (*activate)(void);
} gui_tool_button_t;

void gui_tool_button_init(gui_tool_button_t *, gui_symbol_t, int size, const char *hint, void (*activate)(void));
void gui_tool_button_set(gui_tool_button_t *, gui_symbol_t, int on);
/* The hint of the button under the pointer, or NULL. */
const char *gui_tool_button_hint(const gui_widgets_t *);

#ifdef __cplusplus
}
#endif

#endif
