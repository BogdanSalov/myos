#ifndef MUSIC_VIEW_H
#define MUSIC_VIEW_H

#include <gui_widget.h>
#include <image.h>

/* The parts of the window that libgui doesn't have. */

#define C_BG        0x171C25
#define C_PANEL     0x222B39
#define C_LINE      0x3A4658
#define C_TEXT      0xE8EDF5
#define C_MUTED     0x9AA9BC
#define C_ACCENT    0x69A7FF
#define C_RED       0xEF7777

typedef enum {
    ICON_PLAY, ICON_PAUSE, ICON_STOP, ICON_PREVIOUS, ICON_NEXT, ICON_SHUFFLE,
    ICON_REPEAT, ICON_REPEAT_ONE, ICON_VOLUME, ICON_MUTE, ICON_NOTE, ICON_DISC, ICON_COUNT
} icon_t;

/* Smooth edges, unlike what the renderer draws; size x size at x, y. */
void icon_draw(gui_renderer_t *, icon_t, int x, int y, int size, uint32_t color);

typedef struct {
    gui_widget_t widget;
    icon_t icon;
    int size;
    int primary;                /* on a colored disc */
    int on;                     /* a switch that is on */
    const char *hint;           /* what it does, for the status line */
    void (*activate)(void);
} icon_button_t;

void icon_button_init(icon_button_t *, icon_t, int size, const char *hint, void (*activate)(void));
void icon_button_set(icon_button_t *, icon_t, int on);
/* The hint of the button under the pointer, or NULL. */
const char *icon_button_hint(const gui_widgets_t *);

#define COVER_SIZE 104

/* What is played: cover, title, artist, album, format. */
typedef struct {
    gui_widget_t widget;
    char title[200], artist[200], album[220], format[96];
    const image_t *cover;       /* COVER_SIZE squared; NULL: a note instead */
} now_playing_t;

void now_playing_init(now_playing_t *);

/* The loudness of the frequencies, low ones at the left. */
#define SPECTRUM_BARS 32
#define SPECTRUM_SAMPLES 1024

typedef struct {
    gui_widget_t widget;
    float level[SPECTRUM_BARS], peak[SPECTRUM_BARS];    /* 0..1 */
} spectrum_t;

void spectrum_init(spectrum_t *);
/* samples NULL: silence. Nonzero while something still moves. */
int spectrum_update(spectrum_t *, const float *samples, unsigned rate);

/* Turns the picture file (freed) into a cover in the background; wake is
 * signaled when cover_take has it. serial: whose cover it is. */
void cover_load(uint8_t *file, size_t size, unsigned serial, mx_handle_t wake);
int cover_take(unsigned serial, image_t *out);

#endif
