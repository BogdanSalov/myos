#ifndef GUI_MODEL_H
#define GUI_MODEL_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* A non-owning row model. The application owns its records, supplies stable,
 * unique nonzero IDs and optionally the cell text. Without id(), identity is
 * positional (row+1). All access/notifications are on the GUI thread.
 * Change the backing data first, then publish a reset or changed range.
 * Observers must not change the model, subscribe/unsubscribe or destroy
 * themselves during notification. Unsubscribe before releasing storage. */
typedef struct gui_model gui_model_t;
typedef struct gui_model_observer gui_model_observer_t;
enum { GUI_MODEL_RESET, GUI_MODEL_ROWS_CHANGED };
struct gui_model_observer {
    gui_model_observer_t *next;
    gui_model_t *model;
    void (*changed)(gui_model_observer_t *, int kind, int first, int count);
    void *data;
};
struct gui_model {
    int count;
    uint64_t (*id)(void *data, int row);
    void (*cell)(void *data, int row, int column, char *out, size_t size, uint32_t *color);
    void *data;
    gui_model_observer_t *observers;
    int notifying;
};
void gui_model_init(gui_model_t *, int count, uint64_t (*id)(void *, int),
                    void (*cell)(void *, int, int, char *, size_t, uint32_t *), void *data);
uint64_t gui_model_id(const gui_model_t *, int row);
int gui_model_find(const gui_model_t *, uint64_t id);
/* Observer must initially be zeroed. It may be reused after unobserve. */
int gui_model_observe(gui_model_t *, gui_model_observer_t *,
                       void (*changed)(gui_model_observer_t *, int, int, int), void *data);
int gui_model_unobserve(gui_model_observer_t *);
int gui_model_reset(gui_model_t *, int count);
int gui_model_rows_changed(gui_model_t *, int first, int count);
#ifdef __cplusplus
}
#endif
#endif
