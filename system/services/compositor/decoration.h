#ifndef COMPOSITOR_DECORATION_H
#define COMPOSITOR_DECORATION_H
#include <stdint.h>
/* Shared decoration metrics and visual semantics for all render devices.
 * Content rectangles remain rectangular, including their opaque coverage. */
#define TITLE_H 32
#define BORDER 3
#define CLOSE_W 24
#define BUTTON_GAP 4
#define BUTTON_MARGIN 5
#define BUTTON_Y ((TITLE_H-CLOSE_W)/2)
#define SHADOW_RADIUS 12
#define SHADOW_Y 3
#define SHADOW_OFFSET (SHADOW_RADIUS+SHADOW_Y)
typedef struct {
    uint32_t bar,border,text,button,button_hover,close_hover,accent;
    int radius,shadow_alpha;
} decoration_style_t;
decoration_style_t decoration_style(int active,int flush);
int decoration_inset(int radius,int row);
unsigned decoration_shadow_alpha(int dx,int dy,int strength);
#endif
