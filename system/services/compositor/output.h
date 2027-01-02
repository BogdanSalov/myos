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
    uint8_t *shared;            /* memory for the back buffer that the display can
                                 * copy from by itself; NULL: the renderer's own */
    int fast32;
    frame_clock_t clock;
} output_t;
typedef output_t screen_t;      /* compatibility with the current scene/policy */
extern output_t screen;
#define SCREEN_W ((int) screen.fb.width)
#define SCREEN_H ((int) screen.fb.height)

enum { OUTPUT_CPU_COPY=1u, OUTPUT_NATIVE_IMAGE=2u, OUTPUT_CPU_DIRECT=4u };
/* Opaque device-scoped native image. The driver/display implementation
 * defines the token namespace, format and modifier. No CPU mapping required.
 * On success the display must independently retain the image for scanout
 * until replaced/closed; a renderer completion ticket is not a scanout
 * release fence. On failure the display must not retain the image. */
typedef struct {
    uint64_t device,image,modifier;
    uint32_t width,height,format;
} output_native_image_t;
typedef struct {
    uint32_t width,height,capabilities;
    fb_info_t cpu_layout; // meaningful only with OUTPUT_CPU_COPY
    int optimized;
} render_output_info_t;

/* CPU copy is optional for a native-only display. direct_target is a
 * writable CPU mapping, not client direct scanout. Native present accepts
 * a complete display-sized image and returns 0 or negative errno. */
typedef struct {
    int (*open)(output_t *output, int fd);
    void (*close)(output_t *output);
    void (*present)(output_t *output, const uint8_t *source, gui_rect_t r, int full_pitch);
    uint8_t *(*direct_target)(output_t *output);
    /* Optional, around a frame: before drawing in the back buffer and after
     * the last present */
    void (*begin)(output_t *output);
    void (*end)(output_t *output);
    int (*present_native)(output_t *output,const output_native_image_t *image);
    void (*drain_native)(output_t *output); // retire all scanout references, including on device loss
} display_backend_t;

extern const display_backend_t display_framebuffer_backend;
extern const display_backend_t display_headless_backend;
/* Shared CPU copy implementation; callers validate bounds through output_present. */
void output_copy_rows(output_t *output, const uint8_t *source, gui_rect_t r, int full_pitch);
int output_validate_mode(const fb_info_t *mode);
int output_select(const display_backend_t *backend);
int output_open(int fd);
void output_close(void);
void output_begin(void);
int output_present(const uint8_t *source, gui_rect_t r, int full_pitch);
void output_end(void);
int output_present_native(const output_native_image_t *image);
unsigned output_capabilities(void);
void output_drain_native(void);
uint8_t *output_direct_target(void);

#endif
