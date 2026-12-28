#ifndef GUI_ACTION_H
#define GUI_ACTION_H
#include <gui_menu.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned (*gui_action_state_t)(int id, void *data);
/* One borrowed command catalogue, shared by menus and other controls.
 * IDs must be nonzero and unique. Separators belong to menu layouts, not
 * this catalogue. State adds DISABLED/CHECKED to the descriptor flags.
 * Callbacks run on the GUI thread; state queries must not mutate the UI. */
typedef struct {
    const gui_menu_item_t *items;
    int count;
    gui_menu_activate_t activate;
    gui_action_state_t state;
    void *data;
} gui_actions_t;

const gui_menu_item_t *gui_action_find(const gui_actions_t *, int id);
unsigned gui_action_flags(const gui_actions_t *, int id);
/* Returns 1 when executed, 0 for unknown/disabled commands. */
int gui_action_invoke(const gui_actions_t *, int id);
/* Ctrl/Alt combinations and F1-F12, on initial key press only. */
int gui_shortcut_matches(const char *, const gui_event_t *);
int gui_actions_key(const gui_actions_t *, const gui_event_t *);
/* Resolve IDs into a menu table. ID zero inserts a separator. Borrowed
 * strings stay valid as long as the catalogue does. Returns count or -1. */
int gui_actions_items(const gui_actions_t *, const int *ids, int count,
                      gui_menu_item_t *out, int capacity);
/* Open a context menu from the catalogue. Keep actions alive until closed. */
int gui_actions_popup(const gui_actions_t *, gui_window_t *, int x, int y,
                      const int *ids, int count);
/* Apply dynamic flags to an existing descriptor table, without changing it. */
int gui_action_prepare(const gui_menu_item_t *, int count, gui_menu_item_t *out,
                       int capacity, gui_action_state_t, void *data);
#ifdef __cplusplus
}
#endif
#endif
