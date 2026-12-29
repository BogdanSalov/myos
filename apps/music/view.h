#include <gui_theme.h>
#ifndef MUSIC_VIEW_H
#define MUSIC_VIEW_H

#include <gui_symbols.h>
#include <gui_widget.h>
#include <image.h>

/* The parts of the window that libgui doesn't have. */

#define C_BG (gui_theme_default()->colors[GUI_COLOR_BACKGROUND])
#define C_PANEL (gui_theme_default()->colors[GUI_COLOR_SURFACE])
#define C_LINE (gui_theme_default()->colors[GUI_COLOR_BORDER])
#define C_TEXT (gui_theme_default()->colors[GUI_COLOR_TEXT])
#define C_MUTED (gui_theme_default()->colors[GUI_COLOR_MUTED])
#define C_ACCENT (gui_theme_default()->colors[GUI_COLOR_ACCENT])
#define C_RED       0xEF7777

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
