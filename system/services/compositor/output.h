#ifndef COMPOSITOR_OUTPUT_H
#define COMPOSITOR_OUTPUT_H

#include <stdint.h>
#include <fb.h>
#include <gui.h>
#include "scheduler.h"

/* One output owns its display mode, render target and frame clock. The current
 * desktop policy still addresses a single primary output in logical pixels. */
typedef struct compositor_output {
    fb_info_t fb;
    uint8_t *front;             /* backend-owned CPU mapping, if available */
    uint8_t *back;              /* borrowed view of renderer-managed target */
    int fast32;
    frame_clock_t clock;
} output_t;
typedef output_t screen_t;      /* compatibility with the current scene/policy */
extern output_t screen;
#define SCREEN_W ((int) screen.fb.width)
#define SCREEN_H ((int) screen.fb.height)

/* Synchronous CPU presentation for the first backend. A future GPU backend
 * needs an explicit submission/completion interface, not fake VBlank events.
 * present() copies rows from a target with the output's pitch and format.
 * direct_target is optional: a writable scanout mapping, NOT direct scanout
 * of a client buffer. The caller must only use it while the output is enabled. */
typedef struct {
    int (*open)(output_t *output, int fd);
    void (*close)(output_t *output);
    void (*present)(output_t *output, const uint8_t *source, gui_rect_t r, int full_pitch);
    uint8_t *(*direct_target)(output_t *output);
} display_backend_t;

extern const display_backend_t display_framebuffer_backend;
extern const display_backend_t display_headless_backend;
/* Shared CPU copy implementation; callers validate bounds through output_present. */
void output_copy_rows(output_t *output, const uint8_t *source, gui_rect_t r, int full_pitch);
int output_validate_mode(const fb_info_t *mode);
int output_select(const display_backend_t *backend);
int output_open(int fd);
void output_close(void);
void output_present(const uint8_t *source, gui_rect_t r, int full_pitch);
uint8_t *output_direct_target(void);

#endif
