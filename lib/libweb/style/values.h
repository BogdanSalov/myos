#ifndef WEB_CSS_VALUES_H
#define WEB_CSS_VALUES_H
#include "css.h"
/* The kinds of values in the table CSS_PROPERTIES. */
enum { CSS_TYPE_COLOR, CSS_TYPE_COLOR_AUTO, CSS_TYPE_KW, CSS_TYPE_LEN, CSS_TYPE_LEN_AUTO, CSS_TYPE_LEN_POS, CSS_TYPE_SIZE, CSS_TYPE_MAX_SIZE, CSS_TYPE_LINE_WIDTH, CSS_TYPE_GAP, CSS_TYPE_SPACING, CSS_TYPE_NUM, CSS_TYPE_INT, CSS_TYPE_INT_AUTO, CSS_TYPE_ALPHA,
    CSS_TYPE_FONT_SIZE, CSS_TYPE_FAMILY, CSS_TYPE_WEIGHT, CSS_TYPE_LINE_HEIGHT, CSS_TYPE_CURSOR, CSS_TYPE_DISPLAY, CSS_TYPE_ALIGN, CSS_TYPE_VALIGN, CSS_TYPE_DECORATION, CSS_TYPE_RATIO, CSS_TYPE_CLAMP, CSS_TYPE_FLOW, CSS_TYPE_PAINT, CSS_TYPE_WILL, CSS_TYPE_IDENT, CSS_TYPE_CONTAIN, CSS_TYPE_ANY,
    /* css_read_structure(): */
    CSS_TYPE_STRUCTURES, CSS_TYPE_IMAGES=CSS_TYPE_STRUCTURES, CSS_TYPE_IMAGE, CSS_TYPE_POSITIONS, CSS_TYPE_BG_SIZES, CSS_TYPE_REPEATS, CSS_TYPE_KWS, CSS_TYPE_SHADOW, CSS_TYPE_BORDER_IMAGE, CSS_TYPE_FILTER, CSS_TYPE_TRANSFORM, CSS_TYPE_TRANSLATE, CSS_TYPE_ROTATE, CSS_TYPE_SCALE, CSS_TYPE_ORIGIN, CSS_TYPE_RADIUS, CSS_TYPE_PAIR,
    CSS_TYPE_TRACKS, CSS_TYPE_AREAS, CSS_TYPE_GRID_LINE, CSS_TYPE_CONTENT, CSS_TYPE_COUNTER, CSS_TYPE_CLIP_PATH, CSS_TYPE_CLIP, CSS_TYPE_TRANSITION, CSS_TYPE_ANIMATION };
int css_read_structure(int type,const char *words,css_cur_t *,const css_env_t *,web_arena_t *,const char *base,const void **out);
/* Each takes its part of the text or leaves the cursor and returns 0. */
int css_delim(css_cur_t *,char);
int css_take(css_cur_t *,const char *word);
int css_end(css_cur_t);
int css_read_len(css_cur_t *,const css_env_t *,css_len_t *);
int css_read_position(css_cur_t *,const css_env_t *,css_len_t *x,css_len_t *y);
int css_read_image(css_cur_t *,const css_env_t *,web_arena_t *,const char *base,css_image_t *);
int css_read_timing(css_cur_t *,css_timing_t *); void css_transform_make(css_transform_t *);
/* Pseudo-classes, css_simple_t.pseudo. */
enum { PC_HOVER, PC_ACTIVE, PC_FOCUS, PC_FOCUS_VISIBLE, PC_FOCUS_WITHIN, PC_TARGET, PC_LINK, PC_FIRST, PC_LAST, PC_ONLY, PC_FIRST_TYPE, PC_LAST_TYPE, PC_ONLY_TYPE, PC_EMPTY, PC_ROOT, PC_SCOPE,
    PC_CHECKED, PC_DISABLED, PC_ENABLED, PC_REQUIRED, PC_OPTIONAL, PC_READ_ONLY, PC_READ_WRITE, PC_PLACEHOLDER, PC_VALID, PC_INVALID, PC_INDETERMINATE, PC_OPEN, PC_DEFINED, PC_TARGET_WITHIN, PC_ANCHOR, PC_LTR, PC_RTL, PC_POPOVER, PC_MODAL, PC_FULLSCREEN };
int css_keyword(const css_tok_t *,const char *words); /* index in "a|b|c" or -1 */
#endif
