#ifndef GUI_SELECTION_H
#define GUI_SELECTION_H
#include <gui_model.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Selection owns a vector of IDs, not row positions. A model reset/reorder
 * preserves existing IDs; removed IDs are pruned by sync. Current is a
 * selected ID (zero means none). Anchor is the origin of range selection.
 * Call destroy before releasing or reinitializing storage. */
typedef struct {
    uint64_t *ids;
    size_t count, capacity;
    uint64_t current, anchor;
    int multiple;
} gui_selection_t;
enum { GUI_SELECT_REPLACE, GUI_SELECT_TOGGLE, GUI_SELECT_RANGE };
void gui_selection_init(gui_selection_t *, int multiple);
void gui_selection_destroy(gui_selection_t *);
void gui_selection_clear(gui_selection_t *);
int gui_selection_contains(const gui_selection_t *, uint64_t id);
int gui_selection_current(const gui_selection_t *, const gui_model_t *);
void gui_selection_sync(gui_selection_t *, const gui_model_t *);
/* Choose a row, or -1 to clear. Toggle/range act like replace in single mode.
 * Range replaces the old selection. On allocation failure selection is unchanged. */
int gui_selection_choose(gui_selection_t *, const gui_model_t *, int row, int mode);
int gui_selection_all(gui_selection_t *, const gui_model_t *);
#ifdef __cplusplus
}
#endif
#endif
