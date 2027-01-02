#ifndef WEB_CSS_H
#define WEB_CSS_H
/* The CSS engine of libweb: syntax, property values, selectors and the
 * computed style. The flow: web_sheet_parse() -> rules with typed values,
 * web_styler_*() -> a css_style_t per element, layout/ reads only that. */
#include <web.h>
#include <stddef.h>
#include <stdint.h>
#include <lexbor/html/html.h>
#include "../base/arena.h"

/* ---- values ---- */
typedef uint32_t css_color_t; /* 0xAARRGGBB */
#define CSS_CURRENT 0x00fffffeu /* transparent for a painter, resolved before layout */

enum { CSS_LEN, CSS_AUTO, CSS_NONE, CSS_NORMAL, CSS_MIN_CONTENT, CSS_MAX_CONTENT, CSS_FIT_CONTENT, CSS_CONTENT, CSS_CALC };
typedef struct css_calc css_calc_t;
/* px + pct% of the base. CSS_CALC is a min()/max() that needs the base. */
typedef struct { float px,pct; uint8_t t; const css_calc_t *calc; } css_len_t;
#define CSS_ZERO_PCT 1e-7f
struct css_calc { char op; uint8_t unit; uint16_t n; double v; const css_calc_t *a[3]; const css_calc_t *next; };
float css_len(const css_len_t *,float base); /* auto and keywords are 0 */
static inline int css_is_len(const css_len_t *l){return l->t==CSS_LEN||l->t==CSS_CALC;}
static inline int css_has_pct(const css_len_t *l){return l->t==CSS_CALC||(l->t==CSS_LEN&&l->pct!=0);}

enum { CSS_IMG_NONE, CSS_IMG_URL, CSS_IMG_LINEAR, CSS_IMG_RADIAL, CSS_IMG_CONIC };
typedef struct { css_color_t color; css_len_t pos; uint8_t has_pos,hint; } css_stop_t;
typedef struct css_image {
    uint8_t type,repeating,oklab,to_corner,circle,extent,sized; /* extent: closest-side, closest-corner, farthest-side, farthest-corner */
    int8_t dx,dy;
    float angle; /* degrees, 0 is up, clockwise */
    css_len_t x,y,rx,ry;
    unsigned stop_count; css_stop_t *stops;
    const char *url;
} css_image_t;
/* border-image; the widths and outsets may be numbers: multiples of the border (bit of the side). */
typedef struct { css_image_t image; float slice[4]; css_len_t width[4],outset[4]; uint8_t slice_pct,fill,width_n,outset_n,repeat[2]; } css_border_image_t;
enum { CSS_BI_STRETCH, CSS_BI_REPEAT, CSS_BI_ROUND, CSS_BI_SPACE };
typedef struct css_image_list { const struct css_image_list *next; css_image_t image; } css_image_list_t;
enum { CSS_SIZE_AUTO, CSS_SIZE_COVER, CSS_SIZE_CONTAIN, CSS_SIZE_LEN };
typedef struct css_pos_list { const struct css_pos_list *next; css_len_t x,y; float z; uint8_t kind; } css_pos_list_t; /* positions and sizes */
enum { CSS_REPEAT, CSS_NO_REPEAT, CSS_REPEAT_SPACE, CSS_REPEAT_ROUND };
typedef struct css_kw_list { const struct css_kw_list *next; uint8_t a,b; } css_kw_list_t;
typedef struct css_shadow { const struct css_shadow *next; float x,y,blur,spread; css_color_t color; uint8_t inset; } css_shadow_t;
enum { CSS_TF_MATRIX, CSS_TF_TRANSLATE, CSS_TF_SCALE, CSS_TF_ROTATE, CSS_TF_SKEW, CSS_TF_PERSPECTIVE };
typedef struct css_transform { const struct css_transform *next; uint8_t fn,axis; css_len_t x,y; double z,m[16],turn[2],v[3]; } css_transform_t; /* x, y, z: of TRANSLATE; m: of the others, by columns; kept for animations: turn[0] degrees of ROTATE around axis 0 z, 1 x, 2 y, 3 v; turn of SKEW; z of PERSPECTIVE, 0: none */
void css_mat_mul(double o[16],const double a[16],const double b[16]); /* o may be a */
void css_mat_one(double m[16]);
void css_transform_apply(double m[16],const css_transform_t *list,float w,float h); /* m: times each of the list, for a box of w x h */
int css_mat_flat(const double m[16]); /* nothing of it leaves the plane */
enum { CSS_F_BLUR, CSS_F_BRIGHTNESS, CSS_F_CONTRAST, CSS_F_GRAYSCALE, CSS_F_INVERT, CSS_F_OPACITY, CSS_F_SATURATE, CSS_F_SEPIA, CSS_F_HUE, CSS_F_SHADOW, CSS_F_URL };
typedef struct css_filter { const struct css_filter *next; uint8_t fn; float v; css_shadow_t shadow; const char *url; } css_filter_t;
enum { CSS_TRACK_LEN, CSS_TRACK_FR, CSS_TRACK_AUTO, CSS_TRACK_MIN, CSS_TRACK_MAX, CSS_TRACK_FIT };
typedef struct { uint8_t t; float fr; css_len_t len; } css_breadth_t;
typedef struct { css_breadth_t min,max; } css_track_t;
typedef struct css_line_name { const struct css_line_name *next; const char *name; int line; } css_line_name_t; /* 0-based line */
typedef struct {
    unsigned count; css_track_t *tracks; const css_line_name_t *names;
    /* repeat(auto-fill|auto-fit): tracks [repeat_at,repeat_at+repeat_n) are one turn. */
    uint8_t auto_repeat; /* 1 fill, 2 fit */
    unsigned repeat_at,repeat_n;
    uint8_t subgrid;
} css_tracks_t;
typedef struct { unsigned rows,cols; const char **cells; } css_areas_t;
typedef struct { int line,span; const char *name; } css_grid_line_t; /* line 0 and no name: auto */
enum { CSS_CONTENT_STRING, CSS_CONTENT_ATTR, CSS_CONTENT_COUNTER, CSS_CONTENT_URL, CSS_CONTENT_OPEN_QUOTE, CSS_CONTENT_CLOSE_QUOTE };
typedef struct css_content { const struct css_content *next; uint8_t type,style; const char *text,*separator; } css_content_t;
typedef struct css_counter { const struct css_counter *next; const char *name; int value; } css_counter_t;
enum { CSS_BOX_UNSET, CSS_BOX_MARGIN, CSS_BOX_BORDER, CSS_BOX_PADDING, CSS_BOX_CONTENT };
/* type: 0 only the box, 1 inset, 2 circle, 3 ellipse, 4 polygon, 5 rect() of the old clip, 6 path(), 7 url(); text: of the last two. round: v[4..7] are the corners of 1; at: the centre was written */
typedef struct css_clip { uint8_t type,box,round,at; css_len_t v[8]; unsigned count; css_len_t *points; const char *text; } css_clip_t;
/* One entry per transition or animation of the element. */
typedef struct css_timing { uint8_t type; double a,b,c,d; } css_timing_t; /* 0 cubic-bezier, 1 steps */
typedef struct css_anim {
    const struct css_anim *next; const char *name; float duration,delay,count; /* count<0: infinite */
    uint8_t direction,fill,paused; css_timing_t timing; int prop; /* transition: property or -1 for all */
} css_anim_t;

/* ---- properties ---- */
/* ID, name, inherited, type, keywords in the order of the enum of its field.
 * The field of css_style_t is the lower-case ID. */
#define CSS_ALIGN_WORDS "normal|start|end|center|stretch|flex-start|flex-end|baseline|space-between|space-around|space-evenly|left|right|self-start|self-end|auto"
#define CSS_LINE_WORDS "none|hidden|solid|dashed|dotted|double|groove|ridge|inset|outset"
#define CSS_BLEND_WORDS "normal|multiply|screen|overlay|darken|lighten|color-dodge|color-burn|hard-light|soft-light|difference|exclusion|hue|saturation|color|luminosity|plus-lighter"
#define CSS_PROPERTIES(X) \
X(COLOR,"color",1,COLOR,0) X(FONT_SIZE,"font-size",1,FONT_SIZE,0) X(FONT_FAMILY,"font-family",1,FAMILY,0) X(FONT_WEIGHT,"font-weight",1,WEIGHT,0) \
X(FONT_STYLE,"font-style",1,KW,"normal|italic|oblique") X(FONT_CAPS,"font-variant-caps",1,KW,"normal|small-caps|all-small-caps") \
X(LINE_HEIGHT,"line-height",1,LINE_HEIGHT,0) X(LETTER_SPACING,"letter-spacing",1,SPACING,0) X(WORD_SPACING,"word-spacing",1,SPACING,0) \
X(TEXT_ALIGN,"text-align",1,KW,"start|end|left|right|center|justify|match-parent|-webkit-center|-webkit-left|-webkit-right|-internal-center") \
X(TEXT_INDENT,"text-indent",1,LEN,0) X(TEXT_TRANSFORM,"text-transform",1,KW,"none|uppercase|lowercase|capitalize") \
X(WHITE_SPACE,"white-space",1,KW,"normal|nowrap|pre|pre-wrap|pre-line|break-spaces") X(TEXT_WRAP,"text-wrap",1,KW,"wrap|nowrap|balance|pretty|stable") \
X(WORD_BREAK,"word-break",1,KW,"normal|break-all|keep-all|break-word|auto-phrase") X(OVERFLOW_WRAP,"overflow-wrap",1,KW,"normal|break-word|anywhere") \
X(HYPHENS,"hyphens",1,KW,"manual|none|auto") X(VISIBILITY,"visibility",1,KW,"visible|hidden|collapse") \
X(LIST_TYPE,"list-style-type",1,KW,"disc|none|circle|square|decimal|decimal-leading-zero|lower-alpha|upper-alpha|lower-latin|upper-latin|lower-roman|upper-roman|disclosure-open|disclosure-closed|lower-greek") \
X(LIST_POSITION,"list-style-position",1,KW,"outside|inside") X(LIST_IMAGE,"list-style-image",1,IMAGE,0) \
X(CURSOR,"cursor",1,CURSOR,"auto|default|pointer|text|move|not-allowed|wait|progress|help|crosshair|grab|grabbing|none|col-resize|row-resize|ew-resize|ns-resize|nwse-resize|nesw-resize|zoom-in|zoom-out|all-scroll|copy|n-resize|s-resize|e-resize|w-resize|ne-resize|nw-resize|se-resize|sw-resize|context-menu|cell|alias|no-drop|vertical-text") \
X(POINTER_EVENTS,"pointer-events",1,KW,"auto|none|visiblepainted|visiblefill|visiblestroke|visible|painted|fill|stroke|all") \
X(DIRECTION,"direction",1,KW,"ltr|rtl") X(BORDER_COLLAPSE,"border-collapse",1,KW,"separate|collapse") X(BORDER_SPACING,"border-spacing",1,PAIR,0) \
X(CAPTION_SIDE,"caption-side",1,KW,"top|bottom") X(EMPTY_CELLS,"empty-cells",1,KW,"show|hide") X(TAB_SIZE,"tab-size",1,NUM,0) X(TEXT_SHADOW,"text-shadow",1,SHADOW,0) \
X(FILL,"fill",1,PAINT,0) X(STROKE,"stroke",1,PAINT,0) X(STROKE_WIDTH,"stroke-width",1,LEN,0) X(TEXT_FILL,"-webkit-text-fill-color",1,COLOR,0) X(TEXT_STROKE_COLOR,"-webkit-text-stroke-color",1,COLOR,0) X(TEXT_STROKE_WIDTH,"-webkit-text-stroke-width",1,LEN,0) \
X(USER_SELECT,"user-select",1,KW,"auto|none|text|all|contain") X(UNDERLINE_OFFSET,"text-underline-offset",1,LEN_AUTO,0) X(ACCENT,"accent-color",1,COLOR_AUTO,0) \
X(FILL_OPACITY,"fill-opacity",1,ALPHA,0) X(STROKE_OPACITY,"stroke-opacity",1,ALPHA,0) X(FILL_RULE,"fill-rule",1,KW,"nonzero|evenodd") X(CLIP_RULE,"clip-rule",1,KW,"nonzero|evenodd") \
X(LINECAP,"stroke-linecap",1,KW,"butt|round|square") X(LINEJOIN,"stroke-linejoin",1,KW,"miter|round|bevel|miter-clip|arcs") X(MITER,"stroke-miterlimit",1,NUM,0) X(DASHARRAY,"stroke-dasharray",1,PAINT,0) X(DASHOFFSET,"stroke-dashoffset",1,LEN,0) \
X(TEXT_ANCHOR,"text-anchor",1,KW,"start|middle|end") X(DOMINANT,"dominant-baseline",1,KW,"auto|middle|central|hanging|text-before-edge|text-after-edge|mathematical|alphabetic|ideographic|text-top|text-bottom") X(MARKER_START,"marker-start",1,PAINT,0) X(MARKER_MID,"marker-mid",1,PAINT,0) X(MARKER_END,"marker-end",1,PAINT,0) \
X(CARET_COLOR,"caret-color",1,COLOR_AUTO,0) X(ALIGN_LAST,"text-align-last",1,KW,"auto|start|end|left|right|center|justify|match-parent") X(IMAGE_RENDERING,"image-rendering",1,KW,"auto|pixelated|crisp-edges|-webkit-optimize-contrast") X(SCROLLBAR_COLOR,"scrollbar-color",1,PAINT,0) \
X(COLOR_SCHEME,"color-scheme",1,ANY,0) X(QUOTES,"quotes",1,ANY,0) \
X(DISPLAY,"display",0,DISPLAY,"inline|block|none|inline-block|flex|inline-flex|grid|inline-grid|table|inline-table|table-row|table-row-group|table-header-group|table-footer-group|table-cell|table-column|table-column-group|table-caption|list-item|flow-root|contents|-webkit-box|-webkit-inline-box") \
X(POSITION,"position",0,KW,"static|relative|absolute|fixed|sticky|-webkit-sticky") X(FLOAT,"float",0,KW,"none|left|right|inline-start|inline-end") \
X(CLEAR,"clear",0,KW,"none|left|right|both|inline-start|inline-end") \
X(TOP,"top",0,LEN_AUTO,0) X(RIGHT,"right",0,LEN_AUTO,0) X(BOTTOM,"bottom",0,LEN_AUTO,0) X(LEFT,"left",0,LEN_AUTO,0) X(Z_INDEX,"z-index",0,INT_AUTO,0) \
X(WIDTH,"width",0,SIZE,0) X(HEIGHT,"height",0,SIZE,0) X(MIN_WIDTH,"min-width",0,SIZE,0) X(MIN_HEIGHT,"min-height",0,SIZE,0) X(MAX_WIDTH,"max-width",0,MAX_SIZE,0) X(MAX_HEIGHT,"max-height",0,MAX_SIZE,0) \
X(MARGIN_TOP,"margin-top",0,LEN_AUTO,0) X(MARGIN_RIGHT,"margin-right",0,LEN_AUTO,0) X(MARGIN_BOTTOM,"margin-bottom",0,LEN_AUTO,0) X(MARGIN_LEFT,"margin-left",0,LEN_AUTO,0) \
X(PADDING_TOP,"padding-top",0,LEN_POS,0) X(PADDING_RIGHT,"padding-right",0,LEN_POS,0) X(PADDING_BOTTOM,"padding-bottom",0,LEN_POS,0) X(PADDING_LEFT,"padding-left",0,LEN_POS,0) \
X(BORDER_TOP_WIDTH,"border-top-width",0,LINE_WIDTH,0) X(BORDER_RIGHT_WIDTH,"border-right-width",0,LINE_WIDTH,0) X(BORDER_BOTTOM_WIDTH,"border-bottom-width",0,LINE_WIDTH,0) X(BORDER_LEFT_WIDTH,"border-left-width",0,LINE_WIDTH,0) \
X(BORDER_TOP_STYLE,"border-top-style",0,KW,CSS_LINE_WORDS) X(BORDER_RIGHT_STYLE,"border-right-style",0,KW,CSS_LINE_WORDS) X(BORDER_BOTTOM_STYLE,"border-bottom-style",0,KW,CSS_LINE_WORDS) X(BORDER_LEFT_STYLE,"border-left-style",0,KW,CSS_LINE_WORDS) \
X(BORDER_TOP_COLOR,"border-top-color",0,COLOR,0) X(BORDER_RIGHT_COLOR,"border-right-color",0,COLOR,0) X(BORDER_BOTTOM_COLOR,"border-bottom-color",0,COLOR,0) X(BORDER_LEFT_COLOR,"border-left-color",0,COLOR,0) \
X(RADIUS_TL,"border-top-left-radius",0,RADIUS,0) X(RADIUS_TR,"border-top-right-radius",0,RADIUS,0) X(RADIUS_BR,"border-bottom-right-radius",0,RADIUS,0) X(RADIUS_BL,"border-bottom-left-radius",0,RADIUS,0) \
X(BOX_SIZING,"box-sizing",0,KW,"content-box|border-box") \
X(OVERFLOW_X,"overflow-x",0,KW,"visible|hidden|auto|scroll|clip|overlay") X(OVERFLOW_Y,"overflow-y",0,KW,"visible|hidden|auto|scroll|clip|overlay") \
X(BG_COLOR,"background-color",0,COLOR,0) X(BG_IMAGE,"background-image",0,IMAGES,0) X(BG_POSITION,"background-position",0,POSITIONS,0) X(BG_SIZE,"background-size",0,BG_SIZES,0) \
X(BG_REPEAT,"background-repeat",0,REPEATS,0) X(BG_ATTACHMENT,"background-attachment",0,KWS,"scroll|fixed|local") X(BG_ORIGIN,"background-origin",0,KWS,"padding-box|border-box|content-box") X(BG_CLIP,"background-clip",0,KWS,"border-box|padding-box|content-box|text|border-area") \
X(BG_BLEND,"background-blend-mode",0,KWS,CSS_BLEND_WORDS) X(OPACITY,"opacity",0,ALPHA,0) X(TRANSFORM,"transform",0,TRANSFORM,0) X(TRANSLATE,"translate",0,TRANSLATE,0) X(ROTATE,"rotate",0,ROTATE,0) X(SCALE,"scale",0,SCALE,0) X(ORIGIN,"transform-origin",0,ORIGIN,0) X(TRANSFORM_STYLE,"transform-style",0,KW,"flat|preserve-3d") X(PERSPECTIVE,"perspective",0,MAX_SIZE,0) X(PERSPECTIVE_ORIGIN,"perspective-origin",0,POSITIONS,0) X(BACKFACE,"backface-visibility",0,KW,"visible|hidden") \
X(BORDER_IMAGE,"border-image",0,BORDER_IMAGE,0) X(FILTER,"filter",0,FILTER,0) X(BACKDROP,"backdrop-filter",0,FILTER,0) X(CLIP_PATH,"clip-path",0,CLIP_PATH,0) X(CLIP,"clip",0,CLIP,0) X(MASK_IMAGE,"mask-image",0,IMAGES,0) X(MASK_SIZE,"mask-size",0,BG_SIZES,0) X(MASK_POSITION,"mask-position",0,POSITIONS,0) X(MASK_REPEAT,"mask-repeat",0,REPEATS,0) \
X(BOX_SHADOW,"box-shadow",0,SHADOW,0) X(OUTLINE_WIDTH,"outline-width",0,LINE_WIDTH,0) X(OUTLINE_STYLE,"outline-style",0,KW,CSS_LINE_WORDS "|auto") X(OUTLINE_COLOR,"outline-color",0,COLOR,0) X(OUTLINE_OFFSET,"outline-offset",0,LEN,0) \
X(FLEX_DIRECTION,"flex-direction",0,KW,"row|row-reverse|column|column-reverse") X(FLEX_WRAP,"flex-wrap",0,KW,"nowrap|wrap|wrap-reverse") X(FLEX_GROW,"flex-grow",0,NUM,0) X(FLEX_SHRINK,"flex-shrink",0,NUM,0) X(FLEX_BASIS,"flex-basis",0,SIZE,0) \
X(JUSTIFY_CONTENT,"justify-content",0,ALIGN,CSS_ALIGN_WORDS) X(ALIGN_ITEMS,"align-items",0,ALIGN,CSS_ALIGN_WORDS) X(ALIGN_CONTENT,"align-content",0,ALIGN,CSS_ALIGN_WORDS) X(ALIGN_SELF,"align-self",0,ALIGN,CSS_ALIGN_WORDS) X(JUSTIFY_ITEMS,"justify-items",0,ALIGN,CSS_ALIGN_WORDS) X(JUSTIFY_SELF,"justify-self",0,ALIGN,CSS_ALIGN_WORDS) \
X(ORDER,"order",0,INT,0) X(ROW_GAP,"row-gap",0,GAP,0) X(COLUMN_GAP,"column-gap",0,GAP,0) \
X(GRID_COLUMNS,"grid-template-columns",0,TRACKS,0) X(GRID_ROWS,"grid-template-rows",0,TRACKS,0) X(GRID_AREAS,"grid-template-areas",0,AREAS,0) X(GRID_AUTO_COLUMNS,"grid-auto-columns",0,TRACKS,0) X(GRID_AUTO_ROWS,"grid-auto-rows",0,TRACKS,0) X(GRID_FLOW,"grid-auto-flow",0,FLOW,0) \
X(GRID_ROW_START,"grid-row-start",0,GRID_LINE,0) X(GRID_ROW_END,"grid-row-end",0,GRID_LINE,0) X(GRID_COLUMN_START,"grid-column-start",0,GRID_LINE,0) X(GRID_COLUMN_END,"grid-column-end",0,GRID_LINE,0) \
X(TABLE_LAYOUT,"table-layout",0,KW,"auto|fixed") X(VERTICAL_ALIGN,"vertical-align",0,VALIGN,0) X(TEXT_OVERFLOW,"text-overflow",0,KW,"clip|ellipsis") \
X(DECORATION_LINE,"text-decoration-line",0,DECORATION,0) X(DECORATION_STYLE,"text-decoration-style",0,KW,"solid|double|dotted|dashed|wavy") X(DECORATION_COLOR,"text-decoration-color",0,COLOR,0) X(DECORATION_THICKNESS,"text-decoration-thickness",0,LEN_AUTO,0) \
X(OBJECT_FIT,"object-fit",0,KW,"fill|contain|cover|none|scale-down") X(OBJECT_POSITION,"object-position",0,POSITIONS,0) X(ASPECT_RATIO,"aspect-ratio",0,RATIO,0) \
X(CONTENT,"content",0,CONTENT,0) X(COUNTER_RESET,"counter-reset",0,COUNTER,0) X(COUNTER_SET,"counter-set",0,COUNTER,0) X(COUNTER_INCREMENT,"counter-increment",0,COUNTER,0) X(LINE_CLAMP,"-webkit-line-clamp",0,CLAMP,0) X(BOX_ORIENT,"-webkit-box-orient",0,KW,"horizontal|vertical|inline-axis|block-axis") \
X(BREAK_BEFORE,"break-before",0,KW,"auto|avoid|always|page|left|right|recto|verso|column|avoid-page|avoid-column") X(BREAK_AFTER,"break-after",0,KW,"auto|avoid|always|page|left|right|recto|verso|column|avoid-page|avoid-column") X(COLUMN_COUNT,"column-count",0,INT_AUTO,0) X(COLUMN_WIDTH,"column-width",0,LEN_AUTO,0) X(COLUMN_RULE_WIDTH,"column-rule-width",0,LINE_WIDTH,0) X(COLUMN_RULE_STYLE,"column-rule-style",0,KW,CSS_LINE_WORDS) X(COLUMN_RULE_COLOR,"column-rule-color",0,COLOR,0) X(COLUMN_SPAN,"column-span",0,KW,"none|all") X(BREAK_INSIDE,"break-inside",0,KW,"auto|avoid|avoid-column|avoid-page") \
X(TRANSITION,"transition",0,TRANSITION,0) X(ANIMATION,"animation",0,ANIMATION,0) \
X(APPEARANCE,"appearance",0,KW,"auto|none|button|textfield|searchfield|checkbox|radio|menulist|menulist-button|textarea|listbox|meter|progress-bar") \
X(STOP_COLOR,"stop-color",0,COLOR,0) X(STOP_OPACITY,"stop-opacity",0,ALPHA,0) X(VECTOR_EFFECT,"vector-effect",0,KW,"none|non-scaling-stroke") \
X(ISOLATION,"isolation",0,KW,"auto|isolate") X(BLEND,"mix-blend-mode",0,KW,CSS_BLEND_WORDS) X(WILL_CHANGE,"will-change",0,WILL,0) X(CONTAINER_TYPE,"container-type",0,KW,"normal|size|inline-size") X(CONTAINER_NAME,"container-name",0,IDENT,0) X(CONTAIN,"contain",0,CONTAIN,0) \
X(BOX_BREAK,"box-decoration-break",0,KW,"slice|clone") X(SHAPE_OUTSIDE,"shape-outside",0,CLIP_PATH,0) X(SHAPE_MARGIN,"shape-margin",0,LEN_POS,0) X(SHAPE_THRESHOLD,"shape-image-threshold",0,ALPHA,0) X(CONTENT_VISIBILITY,"content-visibility",0,KW,"visible|auto|hidden") \
X(SCROLLBAR_WIDTH,"scrollbar-width",0,KW,"auto|thin|none") X(SCROLL_BEHAVIOR,"scroll-behavior",0,KW,"auto|smooth") X(RESIZE,"resize",0,KW,"none|both|horizontal|vertical") X(UNICODE_BIDI,"unicode-bidi",0,KW,"normal|embed|isolate|bidi-override|isolate-override|plaintext") X(WRITING_MODE,"writing-mode",1,KW,"horizontal-tb|vertical-rl|vertical-lr")

typedef enum {
#define X(id,name,inherited,type,words) CSS_P_##id,
    CSS_PROPERTIES(X)
#undef X
    CSS_LONGHANDS
} css_prop_t;

enum { CSS_TA_START, CSS_TA_END, CSS_TA_LEFT, CSS_TA_RIGHT, CSS_TA_CENTER, CSS_TA_JUSTIFY, CSS_TA_MATCH, CSS_TA_HEADER, CSS_TA_BLOCKS=16 }; /* HEADER: centred unless the parent says otherwise; BLOCKS: a bit, blocks are aligned too */
enum { CSS_WS_NORMAL, CSS_WS_NOWRAP, CSS_WS_PRE, CSS_WS_PRE_WRAP, CSS_WS_PRE_LINE, CSS_WS_BREAK_SPACES };
enum { CSS_LIST_DISC, CSS_LIST_NONE, CSS_LIST_CIRCLE, CSS_LIST_SQUARE, CSS_LIST_DECIMAL, CSS_LIST_ZERO, CSS_LIST_LOWER_ALPHA, CSS_LIST_UPPER_ALPHA, CSS_LIST_LOWER_LATIN, CSS_LIST_UPPER_LATIN, CSS_LIST_LOWER_ROMAN, CSS_LIST_UPPER_ROMAN, CSS_LIST_OPEN, CSS_LIST_CLOSED, CSS_LIST_GREEK, CSS_LIST_STRING };
enum { CSS_D_INLINE, CSS_D_BLOCK, CSS_D_NONE, CSS_D_INLINE_BLOCK, CSS_D_FLEX, CSS_D_INLINE_FLEX, CSS_D_GRID, CSS_D_INLINE_GRID, CSS_D_TABLE, CSS_D_INLINE_TABLE, CSS_D_ROW, CSS_D_ROW_GROUP, CSS_D_HEADER_GROUP, CSS_D_FOOTER_GROUP, CSS_D_CELL, CSS_D_COLUMN, CSS_D_COLUMN_GROUP, CSS_D_CAPTION, CSS_D_LIST_ITEM, CSS_D_FLOW_ROOT, CSS_D_CONTENTS, CSS_D_WEBKIT_BOX, CSS_D_WEBKIT_INLINE_BOX };
enum { CSS_STATIC, CSS_RELATIVE, CSS_ABSOLUTE, CSS_FIXED, CSS_STICKY };
enum { CSS_LINE_NONE, CSS_LINE_HIDDEN, CSS_LINE_SOLID, CSS_LINE_DASHED, CSS_LINE_DOTTED, CSS_LINE_DOUBLE, CSS_LINE_GROOVE, CSS_LINE_RIDGE, CSS_LINE_INSET, CSS_LINE_OUTSET };
enum { CSS_OVERFLOW_VISIBLE, CSS_OVERFLOW_HIDDEN, CSS_OVERFLOW_AUTO, CSS_OVERFLOW_SCROLL, CSS_OVERFLOW_CLIP };
enum { CSS_A_NORMAL, CSS_A_START, CSS_A_END, CSS_A_CENTER, CSS_A_STRETCH, CSS_A_FLEX_START, CSS_A_FLEX_END, CSS_A_BASELINE, CSS_A_BETWEEN, CSS_A_AROUND, CSS_A_EVENLY, CSS_A_LEFT, CSS_A_RIGHT, CSS_A_SELF_START, CSS_A_SELF_END, CSS_A_AUTO };
enum { CSS_VA_BASELINE, CSS_VA_SUB, CSS_VA_SUPER, CSS_VA_TOP, CSS_VA_TEXT_TOP, CSS_VA_MIDDLE, CSS_VA_BOTTOM, CSS_VA_TEXT_BOTTOM, CSS_VA_LEN };
enum { CSS_DECO_UNDERLINE=1, CSS_DECO_OVERLINE=2, CSS_DECO_THROUGH=4 };
enum { CSS_BGCLIP_BORDER, CSS_BGCLIP_PADDING, CSS_BGCLIP_CONTENT, CSS_BGCLIP_TEXT };
enum { CSS_BGORIGIN_PADDING, CSS_BGORIGIN_BORDER, CSS_BGORIGIN_CONTENT };
enum { CSS_FIT_FILL, CSS_FIT_CONTAIN, CSS_FIT_COVER, CSS_FIT_NONE, CSS_FIT_SCALE_DOWN };

/* Inherited custom properties: a list per element, then its parent's. */
typedef struct css_var { const struct css_var *next; const char *name,*value; uint32_t hash,length; } css_var_t;
/* @property: a name that is not inherited is looked up in the element's own list only. */
typedef struct css_registered { const struct css_registered *next; const char *name; uint32_t length,hash; uint8_t inherits; const css_var_t *initial; } css_registered_t;
typedef struct css_vars { const struct css_vars *parent; const css_var_t *list; const css_var_t **table; uint32_t mask; const css_registered_t *registered; } css_vars_t;

typedef struct css_style {
    /* inherited */
    css_color_t color; float font_size; const char *font_family; short font_weight; unsigned font_resource;
    uint8_t font_style,font_caps,text_align,text_transform,white_space,text_wrap,word_break,overflow_wrap,hyphens,visibility,list_type,list_position;
    uint8_t cursor,pointer_events,direction,border_collapse,caption_side,empty_cells,user_select,writing_mode;
    css_len_t line_height; /* CSS_NORMAL, or px, or CSS_LEN with pct: a number times 100 */
    float letter_spacing,word_spacing,tab_size;
    css_len_t text_indent,border_spacing_x,border_spacing_y,stroke_width,underline_offset;
    const css_image_t *list_image; const char *list_string; const css_shadow_t *text_shadow;
    const char *fill,*stroke,*dasharray,*marker_start,*marker_mid,*marker_end; float fill_opacity,stroke_opacity,miter; css_len_t dashoffset; uint8_t fill_rule,clip_rule,linecap,linejoin,text_anchor,dominant_baseline; /* of SVG */
    css_color_t text_fill,accent,caret_color,text_stroke; float text_stroke_width; const char *scrollbar_color; /* NULL: auto, else two colors */ uint8_t text_fill_set,accent_set,caret_set,align_last,image_rendering,font_fixed,font_mono; /* font_fixed: the size was given in px */
    const css_vars_t *vars;
    /* not inherited */
    uint8_t display,position,float_,clear,box_sizing,overflow_x,overflow_y,z_set,order_set;
    uint8_t flex_direction,flex_wrap,justify_content,align_items,align_content,align_self,justify_items,justify_self;
    uint8_t table_layout,vertical_align,text_overflow,decoration_line,decoration_style,object_fit,grid_flow,appearance,isolation,blend,will_change,box_orient,scrollbar_width,scroll_behavior,resize,unicode_bidi,box_break,content_visibility,break_inside,break_before,break_after,column_span,container_type,contain,column_rule_style;
    uint8_t border_style[4],outline_style;
    int z_index,order,line_clamp,column_count;
    css_len_t inset[4],width,height,min_width,min_height,max_width,max_height,margin[4],padding[4];
    float border_width[4],outline_width,outline_offset,column_rule_width; css_color_t border_color[4],outline_color,column_rule_color;
    css_len_t radius[4][2];
    css_color_t bg_color; const css_image_list_t *bg_image; const css_pos_list_t *bg_position,*bg_size; const css_kw_list_t *bg_repeat,*bg_attachment,*bg_origin,*bg_clip,*bg_blend;
    css_color_t stop_color; float stop_opacity; uint8_t vector_effect;
    float opacity; const css_transform_t *transform,*translate,*rotate,*scale; css_len_t origin_x,origin_y; float origin_z; uint8_t origin_set,keep_3d,backface; css_len_t perspective; const css_pos_list_t *perspective_origin;
    const css_border_image_t *border_image; const css_filter_t *filter,*backdrop; const css_clip_t *clip_path,*clip,*shape_outside; css_len_t shape_margin; float shape_threshold; const css_image_list_t *mask_image; const css_pos_list_t *mask_size,*mask_position; const css_kw_list_t *mask_repeat;
    const css_shadow_t *box_shadow;
    float flex_grow,flex_shrink; css_len_t flex_basis,row_gap,column_gap,column_width;
    const css_tracks_t *grid_columns,*grid_rows,*grid_auto_columns,*grid_auto_rows; const css_areas_t *grid_areas; css_grid_line_t grid_line[4]; /* row start, row end, column start, column end */
    css_len_t vertical_offset; css_color_t decoration_color; css_len_t decoration_thickness;
    const css_pos_list_t *object_position; float ratio; uint8_t ratio_auto;
    const css_content_t *content; uint8_t content_kind; /* 0 normal, 1 none, 2 list */
    const css_counter_t *counter_reset,*counter_set,*counter_increment;
    const css_anim_t *transition,*animation; const char *container_name;
    /* filled while styling */
    float em_parent; uint8_t pseudo,was_inline,inherits,outer,native,styled; uint16_t pseudos; /* styled: of an element; pseudos: those that have rules, a bit for each;  inherits: takes something from its parent that is not inherited by itself; outer: the display that children see, past display:contents; native: a control without a background and border of the page */
} css_style_t;

/* ---- syntax ---- */
enum { CSS_T_END, CSS_T_IDENT, CSS_T_FUNC, CSS_T_AT, CSS_T_HASH, CSS_T_STRING, CSS_T_BAD, CSS_T_URL, CSS_T_NUM, CSS_T_PCT, CSS_T_DIM, CSS_T_WS, CSS_T_DELIM };
typedef struct { uint8_t t,integer,sign; char c; const char *s; size_t n; double v; const char *unit; size_t unit_n; } css_tok_t;
/* `s` of a token points into the text; names with escapes need css_unescape(). */
typedef struct { const char *p,*end; } css_cur_t;
css_tok_t css_next(css_cur_t *);      /* comments are skipped */
css_tok_t css_next_solid(css_cur_t *); /* and white space */
css_tok_t css_peek(css_cur_t);
void css_skip_ws(css_cur_t *);
/* The text up to the matching bracket of an already read opening one; the cursor goes behind it. */
css_cur_t css_block(css_cur_t *,char close);
int css_is(const css_tok_t *,const char *word); /* ident or function name, ASCII case ignored */
int css_word(const char *,size_t,const char *word);
size_t css_unescape(const char *,size_t,char *out,size_t cap);
char *css_dup(web_arena_t *,const char *,size_t); /* unescaped */

/* A parsed value of one longhand. */
enum { CSS_V_NONE, CSS_V_KW, CSS_V_LEN, CSS_V_NUM, CSS_V_COLOR, CSS_V_PTR, CSS_V_TEXT, CSS_V_INHERIT, CSS_V_INITIAL, CSS_V_UNSET, CSS_V_REVERT, CSS_V_VAR };
/* PTR: a parsed structure; TEXT: one that depends on the element (em, currentColor), parsed again with its css_env_t. */
typedef struct { uint8_t t,unit,kind; int kw; double n; css_color_t color; const void *p; size_t len; const char *base; } css_value_t;
typedef struct { uint16_t prop; uint8_t important,logical; css_value_t v; } css_decl_t; /* prop>=CSS_LONGHANDS: custom (p is css_var_t) or shorthand with var() */
typedef struct { css_decl_t *list; size_t count,capacity; web_arena_t *arena; const char *base; int quirks; } css_decls_t; /* quirks: of a page without a doctype, numbers may be pixels */
#define CSS_CUSTOM 0x7fff
#define CSS_KEPT 0x7ffe /* p is a css_var_t, its hash the number for the functions below */
/* kept.c: properties that change nothing here, see there */
int css_kept_find(const char *,size_t); /* -1: none */
const char *css_kept_name(unsigned,int *listed); /* NULL: no more */ const char *css_kept_initial(int); int css_kept_inherited(int); int css_kept_valid(int,const char *,size_t);
const char *css_kept_piece(const char *whole,size_t,int n); /* the longhands of such a shorthand; NULL: no more */
char *css_kept_part(int want,const char *name,const char *value); /* what a declaration of `name` says about it; NULL: nothing */
/* The name a browser writes for other spellings of the same property, and its value where that changes too. */
void css_canonical(const char **name,size_t *,const char **value,size_t *);
int css_find_property(const char *,size_t); int css_property_known(const char *,size_t); /* under exactly this name */
const char *css_property_name(int);
int css_serialize_name(const css_style_t *,const char *name,size_t,char *,size_t cap); /* the same by name: knows transition-duration and the like; <0: no such property */
const char *css_known_name(unsigned); /* longhands, shorthands, other names; NULL behind the last one */
int css_property_inherited(int);
/* Appends the longhands of `name: value`. 0 if the property or the value is unknown. */
int css_parse_declaration(css_decls_t *,const char *name,size_t,const char *value,size_t,int important);
char *css_quirk(const char *name,size_t,const char *value,size_t); /* the value as pages without a doctype may write it (width:100, color:ff0000) with what is missing; NULL: nothing is; free() */
int css_parse_declarations(css_decls_t *,const char *,size_t); /* a style attribute */
int css_read_declaration(css_cur_t *,css_tok_t *name,css_cur_t *value,int *important);
/* A declaration with var(), again with the text that came out of css_resolve_vars(). */
int css_parse_pending(css_decls_t *,const css_decl_t *,const char *,size_t);
const short *css_shorthand_list(int id); /* ends with -1; NULL for a longhand */

/* What relative units and var() need while a value becomes computed. */
typedef struct css_env {
    float em,rem,vw,vh,line_height,cqw,cqh; css_color_t current; int dark;
    const css_vars_t *vars; web_arena_t *arena; int root;
} css_env_t;
css_len_t css_compute_len(const css_value_t *,const css_env_t *);
/* One number, percentage, dimension or math function at the cursor. kind: 0 number, 1 length or
 * percentage, 2 angle (degrees), 3 time (seconds), 4 fr, 5 resolution. env may be NULL. */
int css_read_number(css_cur_t *,const css_env_t *,int *kind,css_value_t *);
int css_read_color(css_cur_t *,const css_env_t *,css_color_t *,int *current);
int css_parse_color(const char *,size_t,const css_env_t *,css_color_t *);
int css_parse_length(const char *,size_t,const css_env_t *,css_len_t *);
/* Replaces var() and env(); NULL when a variable is missing. */
char *css_resolve_vars(const css_vars_t *,const char *,size_t,web_arena_t *,size_t *len);
const css_var_t *css_var_find(const css_vars_t *,const char *,size_t);
void css_style_initial(css_style_t *);
void css_style_inherit(css_style_t *,const css_style_t *parent);
void css_apply(css_style_t *,int prop,const css_value_t *,const css_style_t *parent,const css_style_t *initial,const css_env_t *);
void css_apply_anim_part(css_style_t *,const css_decl_t *,web_arena_t *); /* transition-duration and the like */
float css_line_height(const css_style_t *); /* 0 is `normal` */
/* Text of a computed property for getComputedStyle(). */
int css_serialize(const css_style_t *,int prop,char *out,size_t cap);
/* A value the way browsers write it; free(). env: as a computed one. */
enum { CSS_TIDY_LOWER=1, CSS_TIDY_LENGTHS=2 /* 0 is 0px */, CSS_TIDY_RAW=4 /* no spaces around "/" */ };
char *css_tidy(const char *,size_t,int how,const css_env_t *); int css_tidy_how(int prop); /* for values of this property */
int css_supports(const char *name,size_t,const char *value,size_t);
/* mix.c: values between two styles, for animations. */
typedef struct { uint16_t at,size,at2,size2; } css_field_t; /* places in css_style_t */
css_field_t css_field(int prop,int *type);
int css_same(const css_style_t *,const css_style_t *,int prop); int css_animatable(int prop);
int css_mix(css_style_t *out,int prop,const css_style_t *a,const css_style_t *b,double t,web_arena_t *); /* 0: these two have nothing between them, the value switches in the middle */
void css_keep(css_style_t *,const css_style_t *from,web_arena_t *); /* a copy for css_same() and css_mix() that outlives the memory of `from` */
double css_ease(const css_timing_t *,double t);

/* ---- selectors ---- */
typedef struct css_simple css_simple_t;
typedef struct css_complex css_complex_t;
typedef struct css_selector { css_complex_t *first; } css_selector_t; /* a list */
enum { CSS_PE_NONE, CSS_PE_BEFORE, CSS_PE_AFTER, CSS_PE_MARKER, CSS_PE_PLACEHOLDER, CSS_PE_SELECTION, CSS_PE_BACKDROP, CSS_PE_FIRST_LETTER, CSS_PE_FIRST_LINE, CSS_PE_OTHER };
struct css_complex {
    css_complex_t *next; css_simple_t *last; /* compounds from right to left */
    uint32_t specificity; uint8_t pseudo,stateful,tree; /* stateful: depends on :hover, :focus... */
    css_simple_t *behind; /* of ::slotted() and ::part(), tree says which: what the element itself must be; `last` is about the slot or the host */
};
enum { CSS_S_ANY, CSS_S_TAG, CSS_S_ID, CSS_S_CLASS, CSS_S_ATTR, CSS_S_PSEUDO, CSS_S_NTH, CSS_S_NTH_LAST, CSS_S_NTH_TYPE, CSS_S_NTH_LAST_TYPE, CSS_S_NOT, CSS_S_IS, CSS_S_WHERE, CSS_S_HAS, CSS_S_LANG, CSS_S_NEVER, CSS_S_HOST, CSS_S_HOST_CONTEXT, CSS_S_PART };
enum { CSS_TREE_SLOTTED=1, CSS_TREE_PART };
struct css_simple {
    css_simple_t *next;      /* the same compound */
    css_simple_t *left;      /* first simple of the compound on the left */
    char combinator;         /* between that and this: ' ', '>', '+', '~'; set on the first simple */
    uint8_t type,op,flags; int a,b,pseudo;
    uint32_t hash; const char *name; size_t length; const char *value; size_t value_length;
    uintptr_t tag;
    css_selector_t *list;
};
/* parent is what & means, NULL at the top level. NULL result: the whole list is invalid. */
css_selector_t *css_parse_selector(web_arena_t *,const char *,size_t,const css_selector_t *parent,int relative);
enum { CSS_CONTROL_CHECKED, CSS_CONTROL_EMPTY, CSS_CONTROL_VALID, CSS_CONTROL_INDETERMINATE, CSS_CONTROL_POPOVER, CSS_CONTROL_MODAL, CSS_CONTROL_FULLSCREEN };
typedef struct {
    const lxb_dom_node_t *hover,*active,*focus,*target,*scope; int focus_visible; unsigned budget; /* steps of :has() left */
    /* The live state of a form control; -1 when only its attributes count. */
    int (*control)(void *,const lxb_dom_node_t *,int what); void *control_ctx;
    const lxb_dom_node_t *anchor; /* of the :has() being matched */
    const lxb_dom_node_t *host; /* of the shadow tree whose rules are being matched */
    const lxb_dom_node_t *(*above)(const lxb_dom_node_t *); /* the parent on the screen: through slots and out of shadow trees. NULL: there are none */
} css_state_t;
int css_match(const css_complex_t *,const lxb_dom_node_t *,css_state_t *);
int css_match_list(const css_selector_t *,const lxb_dom_node_t *,css_state_t *);
int css_match_tree(const css_complex_t *,const lxb_dom_node_t *n,const lxb_dom_node_t *from,css_state_t *); /* ::slotted() and ::part(): from is the slot or the host */
int css_about_host(const css_complex_t *); /* :host is in its last compound */
const char *css_attr(const lxb_dom_node_t *,const char *name,size_t *n); /* NULL if absent */

/* ---- style sheets ---- */
/* What @media and @container ask. */
typedef struct { float width,height,dppx; int dark,print,touch,reduced_motion,scripting; } css_media_t;
enum { CSS_COND_MEDIA, CSS_COND_CONTAINER };
typedef struct css_cond { const struct css_cond *up; uint8_t kind; const char *text,*name; size_t length; unsigned index; } css_cond_t; /* all of the chain must hold */
typedef struct { const css_complex_t *selector; const css_decl_t *decls; unsigned count; uint8_t normal,important; const css_cond_t *cond; unsigned layer; } css_rule_t; /* layer 0: none, else layers[layer-1] */
typedef struct css_import { const struct css_import *next; const char *url; const css_cond_t *cond; const char *layer; } css_import_t;
typedef struct { float at; const css_decl_t *decls; unsigned count; css_timing_t timing; uint8_t timed; } css_frame_t;
typedef struct css_keyframes { const struct css_keyframes *next; const char *name; const css_frame_t *frames; unsigned count; const css_cond_t *cond; } css_keyframes_t; /* sorted by at */
typedef struct css_font_source { const struct css_font_source *next; const char *url,*local,*format; } css_font_source_t;
typedef struct css_font_face { const struct css_font_face *next; const char *family; const css_font_source_t *sources; short weight_min,weight_max; uint8_t italic; const char *range; const css_cond_t *cond; } css_font_face_t;
typedef struct {
    web_arena_t arena; css_rule_t *rules; size_t rule_count,rule_capacity;
    const char **layers; size_t layer_count,layer_capacity; /* dotted names in order of appearance */
    const css_import_t *imports; const css_keyframes_t *keyframes; const css_font_face_t *fonts; const css_registered_t *registered;
    unsigned cond_count,serial,states; /* states: some rule depends on :hover and the like */
    int containers;
} css_sheet_t;
css_sheet_t *css_sheet_parse(const char *text,size_t,const char *base,int quirks); /* the text is copied */
void css_sheet_free(css_sheet_t *);
char *css_media_text(const char *,size_t,const css_media_t *); /* the query in its normal form; free() */
int css_media_match(const char *,size_t,const css_media_t *);
int css_supports_condition(const char *,size_t); /* what stands after @supports */
/* width and height <0: the container has no such size. */
int css_container_match(const char *,size_t,float width,float height,float em,const css_vars_t *);
/* Attributes such as bgcolor= as declarations. */
int css_node_rtl(const lxb_dom_node_t *); /* 1 or 0 from dir="" or, where that asks for it, from the text; -1: says nothing itself */
void css_hints(css_decls_t *,const lxb_dom_node_t *);

/* ---- the cascade ---- */
typedef struct css_styler css_styler_t;
typedef struct {
    css_style_t *place; /* where the style that is being made will stand in the end; NULL: where it is made */
    css_media_t media; css_state_t state;
    /* Size of the nearest container of the element with that name (NULL: any); 0 if there is none. */
    int (*container)(void *,const lxb_dom_node_t *,const char *name,int axis,float *w,float *h); void *container_ctx;
    const char *base; /* of inline styles */
    int quirks; /* the page has no doctype */
    /* Shadow trees (NULL without any): the root in an element, the slot an element stands in, the element of a root and the styler for what is inside. */
    const lxb_dom_node_t *(*shadow)(const lxb_dom_node_t *),*(*slot)(const lxb_dom_node_t *),*(*host)(const lxb_dom_node_t *); struct css_styler *(*inner)(const lxb_dom_node_t *root);
    /* Animations: changes a style before css_style_finish(). */
    void (*animate)(void *,const lxb_dom_node_t *,int pseudo,css_style_t *,const css_style_t *parent,const css_style_t *initial,const css_env_t *,web_arena_t *); void *animate_ctx;
} css_context_t;
void css_style_finish(css_style_t *,const css_style_t *parent);
void css_apply_decl(css_style_t *,const css_decl_t *,const css_style_t *parent,const css_style_t *initial,const css_env_t *,web_arena_t *,uint32_t *set); /* also shorthands and var(); set: a bit for each property that changed, may be NULL */
css_styler_t *css_styler_create(const css_context_t *);
css_styler_t *css_styler_scoped(const css_context_t *); /* for shadow trees: only their own rules, used by the main one through inner() */
void css_styler_destroy(css_styler_t *);
css_context_t *css_styler_context(css_styler_t *);
/* What has to be looked at again when a class, a state or a place among the siblings changes: the compounds of all selectors that name it. */
enum { CSS_WATCH_CLASS, CSS_WATCH_ID, CSS_WATCH_ATTR, CSS_WATCH_STATE, CSS_WATCH_FIRST, CSS_WATCH_LAST, CSS_WATCH_NTH, CSS_WATCH_NTH_LAST, CSS_WATCH_NEXT, CSS_WATCH_FOLLOWING, CSS_WATCH_EMPTY, CSS_WATCH_HAS };
/* Whose style it is, from the element that matches the compound: its own, of all in it, of the siblings after it, of all in them, of those around it, of any. */
enum { CSS_SELF=1, CSS_INSIDE=2, CSS_AFTER=4, CSS_INSIDE_AFTER=8, CSS_AROUND=16 /* :has() of those around may see it */, CSS_ANY=32 };
typedef struct css_watch { const struct css_watch *next; const css_simple_t *compound; uint32_t hash; uint8_t kind,where; } css_watch_t;
const css_watch_t *css_styler_watch(const css_styler_t *,int kind,uint32_t hash); /* the first one of a list that holds others too; hash: of the name in lower case, a PC_ number, else 0 */
int css_compound_has(const css_simple_t *,const lxb_dom_node_t *,css_state_t *); /* its :has() fit */
int css_compound_may(const css_simple_t *,const lxb_dom_node_t *,int but); /* tag, id, classes and attributes fit; but: a CSS_S_ type that isn't looked at */
int css_styler_asks_inside(const css_styler_t *); /* :has() is used: 1, and about siblings: 2 */
/* Sheets in the order of the document; the styler borrows them. */
int css_styler_add(css_styler_t *,const css_sheet_t *,const css_cond_t *,const char *layer);
int css_styler_finish(css_styler_t *);
/* The style of the element or of its pseudo-element (NULL when that has no rules). Lives in the arena. */
css_style_t *css_styler_style(css_styler_t *,const lxb_dom_node_t *,int pseudo,const css_style_t *parent,const char *inline_style,size_t inline_length,web_arena_t *);
/* The winning declaration of a property that is only kept (css_kept_find()): its text, NULL without one. free() */
char *css_styler_kept(css_styler_t *,const lxb_dom_node_t *,int pseudo,int kept,const char *inline_style,size_t inline_length);
/* Around the children of an element: lets the styler skip rules for other parents early. */
void css_styler_enter(css_styler_t *,const lxb_dom_node_t *);
void css_styler_leave(css_styler_t *,const lxb_dom_node_t *);
const css_style_t *css_styler_initial(css_styler_t *);
void css_styler_part(css_styler_t *); /* before the scoped ones are joined (again): forgets those of the last time */
void css_styler_join(css_styler_t *,css_styler_t *scoped); /* what its rules depend on counts for the main one too */
const css_keyframes_t *css_styler_keyframes(css_styler_t *,const char *name);
const css_font_face_t *css_styler_font(css_styler_t *,const css_font_face_t *after); /* iterates */
unsigned css_styler_states(const css_styler_t *);
int css_styler_containers(const css_styler_t *);
/* ---- styles kept from one layout to the next: reuse.c ---- */
typedef struct css_reuse css_reuse_t;
/* What differs: the picture, the layout, what the children inherit, what they get only by `inherit`, a drawing in an <svg>. */
enum { CSS_DIFF_PAINT=1, CSS_DIFF_LAYOUT=2, CSS_DIFF_DOWN=4, CSS_DIFF_OWN=8, CSS_DIFF_DRAWING=16 };
unsigned css_style_diff(const css_style_t *,const css_style_t *);
css_reuse_t *css_reuse_create(void); void css_reuse_free(css_reuse_t *);
void css_reuse_clear(css_reuse_t *); /* all of them may be wrong; the old ones stay in memory until css_reuse_settle() */
void css_reuse_drop_old(css_reuse_t *);
void css_reuse_settle(css_reuse_t *,css_styler_t *); /* the layout with the new styles is there */
void css_reuse_spoil(css_reuse_t *); /* the next css_reuse_run() gives up */
/* The style as css_styler_style() makes it, from before if it is there; stays at its place until css_reuse_clear(). keep: called for one from before. */
css_style_t *css_reuse_style(css_reuse_t *,css_styler_t *,const lxb_dom_node_t *,int pseudo,const css_style_t *parent,int (*keep)(void *,const lxb_dom_node_t *,int pseudo),void *ctx);
css_style_t *css_reuse_root(css_reuse_t *); /* a place for the style around the document */
css_style_t *css_reuse_find(css_reuse_t *,const lxb_dom_node_t *); /* NULL: not made, or something about it is going to change */
int css_reuse_has(const css_reuse_t *,const lxb_dom_node_t *); /* only the address is looked at */
void **css_reuse_drawing(css_reuse_t *,const lxb_dom_node_t *,web_arena_t **); /* of an <svg>: made with its styles, in this memory, gone with them */
void css_reuse_drawings_drop(css_reuse_t *);
/* Changes of the document; they only make notes. 1: the boxes change too, whatever the styles say. */
int css_reuse_attribute(css_reuse_t *,css_styler_t *,const lxb_dom_node_t *,const char *name,const char *before,const char *now); /* now and before: NULL for none */
int css_reuse_children(css_reuse_t *,css_styler_t *,const lxb_dom_node_t *parent,const lxb_dom_node_t *child,int leaves); /* it stands in its place: after it came, before it goes */
int css_reuse_text(css_reuse_t *,css_styler_t *,const lxb_dom_node_t *parent);
void css_reuse_state(css_reuse_t *,css_styler_t *); /* compares hover, focus and so on with those of the last time */
void css_reuse_controls(css_reuse_t *,css_styler_t *,const lxb_dom_node_t *root); /* fields were filled, checked, opened */
void css_reuse_mark(css_reuse_t *,const lxb_dom_node_t *,int where); /* CSS_SELF and the others */
int css_reuse_pending(const css_reuse_t *);
/* Makes the noted styles again and tells of each that differs; `now` is in its place already. 0: too much changes, all of them have to go. */
int css_reuse_run(css_reuse_t *,css_styler_t *,void (*changed)(void *,const lxb_dom_node_t *,int pseudo,const css_style_t *before,css_style_t *now,unsigned diff),void *);
extern const char css_ua_sheet[],css_ua_quirks[];

#endif
