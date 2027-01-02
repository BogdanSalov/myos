/* The table of CSS properties: names, shorthands, parsing of a declaration,
 * and how a winning value becomes a field of css_style_t. Interface: css.h. */
#include "values.h"
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

typedef struct {const char *name;uint8_t inherited,type;const char *words;} prop_t;
static const prop_t props[CSS_LONGHANDS]={
#define X(id,name,inherited,type,words) [CSS_P_##id]={name,inherited,CSS_TYPE_##type,words},
    CSS_PROPERTIES(X)
#undef X
};
const char *css_property_name(int p){return p>=0&&p<CSS_LONGHANDS?props[p].name:NULL;}
int css_property_inherited(int p){return p>=0&&p<CSS_LONGHANDS&&props[p].inherited;}

/* ---- fields ---- */
#define F(field) .at=offsetof(css_style_t,field),.size=sizeof(((css_style_t *)0)->field)
#define G(field) .at2=offsetof(css_style_t,field),.size2=sizeof(((css_style_t *)0)->field)
static const css_field_t fields[CSS_LONGHANDS]={
    [CSS_P_COLOR]={F(color)},[CSS_P_FONT_SIZE]={F(font_size)},[CSS_P_FONT_FAMILY]={F(font_family)},[CSS_P_FONT_WEIGHT]={F(font_weight)},[CSS_P_FONT_STYLE]={F(font_style)},[CSS_P_FONT_CAPS]={F(font_caps)},
    [CSS_P_LINE_HEIGHT]={F(line_height)},[CSS_P_LETTER_SPACING]={F(letter_spacing)},[CSS_P_WORD_SPACING]={F(word_spacing)},[CSS_P_TEXT_ALIGN]={F(text_align)},[CSS_P_TEXT_INDENT]={F(text_indent)},[CSS_P_TEXT_TRANSFORM]={F(text_transform)},
    [CSS_P_WHITE_SPACE]={F(white_space)},[CSS_P_TEXT_WRAP]={F(text_wrap)},[CSS_P_WORD_BREAK]={F(word_break)},[CSS_P_OVERFLOW_WRAP]={F(overflow_wrap)},[CSS_P_HYPHENS]={F(hyphens)},[CSS_P_VISIBILITY]={F(visibility)},
    [CSS_P_LIST_TYPE]={F(list_type),G(list_string)},[CSS_P_LIST_POSITION]={F(list_position)},[CSS_P_LIST_IMAGE]={F(list_image)},[CSS_P_CURSOR]={F(cursor)},[CSS_P_POINTER_EVENTS]={F(pointer_events)},[CSS_P_DIRECTION]={F(direction)},
    [CSS_P_BORDER_COLLAPSE]={F(border_collapse)},[CSS_P_BORDER_SPACING]={F(border_spacing_x),G(border_spacing_y)},[CSS_P_CAPTION_SIDE]={F(caption_side)},[CSS_P_EMPTY_CELLS]={F(empty_cells)},[CSS_P_TAB_SIZE]={F(tab_size)},[CSS_P_TEXT_SHADOW]={F(text_shadow)},
    [CSS_P_FILL]={F(fill)},[CSS_P_STROKE]={F(stroke)},[CSS_P_STROKE_WIDTH]={F(stroke_width)},[CSS_P_FILL_OPACITY]={F(fill_opacity)},[CSS_P_STROKE_OPACITY]={F(stroke_opacity)},[CSS_P_FILL_RULE]={F(fill_rule)},[CSS_P_CLIP_RULE]={F(clip_rule)},[CSS_P_LINECAP]={F(linecap)},[CSS_P_LINEJOIN]={F(linejoin)},[CSS_P_MITER]={F(miter)},[CSS_P_DASHARRAY]={F(dasharray)},[CSS_P_DASHOFFSET]={F(dashoffset)},[CSS_P_TEXT_ANCHOR]={F(text_anchor)},[CSS_P_DOMINANT]={F(dominant_baseline)},[CSS_P_MARKER_START]={F(marker_start)},[CSS_P_MARKER_MID]={F(marker_mid)},[CSS_P_MARKER_END]={F(marker_end)},[CSS_P_STOP_COLOR]={F(stop_color)},[CSS_P_STOP_OPACITY]={F(stop_opacity)},[CSS_P_VECTOR_EFFECT]={F(vector_effect)},
    [CSS_P_TEXT_FILL]={F(text_fill),G(text_fill_set)},[CSS_P_TEXT_STROKE_COLOR]={F(text_stroke)},[CSS_P_TEXT_STROKE_WIDTH]={F(text_stroke_width)},[CSS_P_BORDER_IMAGE]={F(border_image)},[CSS_P_USER_SELECT]={F(user_select)},[CSS_P_UNDERLINE_OFFSET]={F(underline_offset)},[CSS_P_ACCENT]={F(accent),G(accent_set)},[CSS_P_WRITING_MODE]={F(writing_mode)},[CSS_P_CARET_COLOR]={F(caret_color),G(caret_set)},[CSS_P_ALIGN_LAST]={F(align_last)},[CSS_P_IMAGE_RENDERING]={F(image_rendering)},[CSS_P_SCROLLBAR_COLOR]={F(scrollbar_color)},
    [CSS_P_DISPLAY]={F(display)},[CSS_P_POSITION]={F(position)},[CSS_P_FLOAT]={F(float_)},[CSS_P_CLEAR]={F(clear)},[CSS_P_TOP]={F(inset[0])},[CSS_P_RIGHT]={F(inset[1])},[CSS_P_BOTTOM]={F(inset[2])},[CSS_P_LEFT]={F(inset[3])},[CSS_P_Z_INDEX]={F(z_index),G(z_set)},
    [CSS_P_WIDTH]={F(width)},[CSS_P_HEIGHT]={F(height)},[CSS_P_MIN_WIDTH]={F(min_width)},[CSS_P_MIN_HEIGHT]={F(min_height)},[CSS_P_MAX_WIDTH]={F(max_width)},[CSS_P_MAX_HEIGHT]={F(max_height)},
    [CSS_P_MARGIN_TOP]={F(margin[0])},[CSS_P_MARGIN_RIGHT]={F(margin[1])},[CSS_P_MARGIN_BOTTOM]={F(margin[2])},[CSS_P_MARGIN_LEFT]={F(margin[3])},[CSS_P_PADDING_TOP]={F(padding[0])},[CSS_P_PADDING_RIGHT]={F(padding[1])},[CSS_P_PADDING_BOTTOM]={F(padding[2])},[CSS_P_PADDING_LEFT]={F(padding[3])},
    [CSS_P_BORDER_TOP_WIDTH]={F(border_width[0])},[CSS_P_BORDER_RIGHT_WIDTH]={F(border_width[1])},[CSS_P_BORDER_BOTTOM_WIDTH]={F(border_width[2])},[CSS_P_BORDER_LEFT_WIDTH]={F(border_width[3])},
    [CSS_P_BORDER_TOP_STYLE]={F(border_style[0])},[CSS_P_BORDER_RIGHT_STYLE]={F(border_style[1])},[CSS_P_BORDER_BOTTOM_STYLE]={F(border_style[2])},[CSS_P_BORDER_LEFT_STYLE]={F(border_style[3])},
    [CSS_P_BORDER_TOP_COLOR]={F(border_color[0])},[CSS_P_BORDER_RIGHT_COLOR]={F(border_color[1])},[CSS_P_BORDER_BOTTOM_COLOR]={F(border_color[2])},[CSS_P_BORDER_LEFT_COLOR]={F(border_color[3])},
    [CSS_P_RADIUS_TL]={F(radius[0])},[CSS_P_RADIUS_TR]={F(radius[1])},[CSS_P_RADIUS_BR]={F(radius[2])},[CSS_P_RADIUS_BL]={F(radius[3])},[CSS_P_BOX_SIZING]={F(box_sizing)},[CSS_P_OVERFLOW_X]={F(overflow_x)},[CSS_P_OVERFLOW_Y]={F(overflow_y)},
    [CSS_P_BG_COLOR]={F(bg_color)},[CSS_P_BG_IMAGE]={F(bg_image)},[CSS_P_BG_POSITION]={F(bg_position)},[CSS_P_BG_SIZE]={F(bg_size)},[CSS_P_BG_REPEAT]={F(bg_repeat)},[CSS_P_BG_ATTACHMENT]={F(bg_attachment)},[CSS_P_BG_ORIGIN]={F(bg_origin)},[CSS_P_BG_CLIP]={F(bg_clip)},[CSS_P_BG_BLEND]={F(bg_blend)},
    [CSS_P_OPACITY]={F(opacity)},[CSS_P_TRANSFORM]={F(transform)},[CSS_P_TRANSLATE]={F(translate)},[CSS_P_ROTATE]={F(rotate)},[CSS_P_SCALE]={F(scale)},[CSS_P_TRANSFORM_STYLE]={F(keep_3d)},[CSS_P_PERSPECTIVE]={F(perspective)},[CSS_P_PERSPECTIVE_ORIGIN]={F(perspective_origin)},[CSS_P_BACKFACE]={F(backface)},[CSS_P_ORIGIN]={.at=offsetof(css_style_t,origin_x),.size=offsetof(css_style_t,origin_set)+1-offsetof(css_style_t,origin_x)},
    [CSS_P_FILTER]={F(filter)},[CSS_P_BACKDROP]={F(backdrop)},[CSS_P_CLIP_PATH]={F(clip_path)},[CSS_P_CLIP]={F(clip)},[CSS_P_MASK_IMAGE]={F(mask_image)},[CSS_P_MASK_SIZE]={F(mask_size)},[CSS_P_MASK_POSITION]={F(mask_position)},[CSS_P_MASK_REPEAT]={F(mask_repeat)},
    [CSS_P_BOX_SHADOW]={F(box_shadow)},[CSS_P_OUTLINE_WIDTH]={F(outline_width)},[CSS_P_OUTLINE_STYLE]={F(outline_style)},[CSS_P_OUTLINE_COLOR]={F(outline_color)},[CSS_P_OUTLINE_OFFSET]={F(outline_offset)},
    [CSS_P_FLEX_DIRECTION]={F(flex_direction)},[CSS_P_FLEX_WRAP]={F(flex_wrap)},[CSS_P_FLEX_GROW]={F(flex_grow)},[CSS_P_FLEX_SHRINK]={F(flex_shrink)},[CSS_P_FLEX_BASIS]={F(flex_basis)},
    [CSS_P_JUSTIFY_CONTENT]={F(justify_content)},[CSS_P_ALIGN_ITEMS]={F(align_items)},[CSS_P_ALIGN_CONTENT]={F(align_content)},[CSS_P_ALIGN_SELF]={F(align_self)},[CSS_P_JUSTIFY_ITEMS]={F(justify_items)},[CSS_P_JUSTIFY_SELF]={F(justify_self)},
    [CSS_P_ORDER]={F(order)},[CSS_P_ROW_GAP]={F(row_gap)},[CSS_P_COLUMN_GAP]={F(column_gap)},[CSS_P_GRID_COLUMNS]={F(grid_columns)},[CSS_P_GRID_ROWS]={F(grid_rows)},[CSS_P_GRID_AREAS]={F(grid_areas)},[CSS_P_GRID_AUTO_COLUMNS]={F(grid_auto_columns)},[CSS_P_GRID_AUTO_ROWS]={F(grid_auto_rows)},[CSS_P_GRID_FLOW]={F(grid_flow)},
    [CSS_P_GRID_ROW_START]={F(grid_line[0])},[CSS_P_GRID_ROW_END]={F(grid_line[1])},[CSS_P_GRID_COLUMN_START]={F(grid_line[2])},[CSS_P_GRID_COLUMN_END]={F(grid_line[3])},
    [CSS_P_TABLE_LAYOUT]={F(table_layout)},[CSS_P_VERTICAL_ALIGN]={F(vertical_align),G(vertical_offset)},[CSS_P_TEXT_OVERFLOW]={F(text_overflow)},[CSS_P_DECORATION_LINE]={F(decoration_line)},[CSS_P_DECORATION_STYLE]={F(decoration_style)},[CSS_P_DECORATION_COLOR]={F(decoration_color)},[CSS_P_DECORATION_THICKNESS]={F(decoration_thickness)},
    [CSS_P_OBJECT_FIT]={F(object_fit)},[CSS_P_OBJECT_POSITION]={F(object_position)},[CSS_P_ASPECT_RATIO]={F(ratio),G(ratio_auto)},[CSS_P_CONTENT]={F(content),G(content_kind)},[CSS_P_COUNTER_RESET]={F(counter_reset)},[CSS_P_COUNTER_SET]={F(counter_set)},[CSS_P_COUNTER_INCREMENT]={F(counter_increment)},[CSS_P_LINE_CLAMP]={F(line_clamp)},[CSS_P_BOX_ORIENT]={F(box_orient)},
    [CSS_P_BREAK_BEFORE]={F(break_before)},[CSS_P_BREAK_AFTER]={F(break_after)},[CSS_P_COLUMN_COUNT]={F(column_count)},[CSS_P_COLUMN_WIDTH]={F(column_width)},[CSS_P_COLUMN_RULE_WIDTH]={F(column_rule_width)},[CSS_P_COLUMN_RULE_STYLE]={F(column_rule_style)},[CSS_P_COLUMN_RULE_COLOR]={F(column_rule_color)},[CSS_P_COLUMN_SPAN]={F(column_span)},[CSS_P_BREAK_INSIDE]={F(break_inside)},
    [CSS_P_TRANSITION]={F(transition)},[CSS_P_ANIMATION]={F(animation)},[CSS_P_APPEARANCE]={F(appearance)},[CSS_P_ISOLATION]={F(isolation)},[CSS_P_BLEND]={F(blend)},[CSS_P_WILL_CHANGE]={F(will_change)},[CSS_P_CONTAINER_TYPE]={F(container_type)},[CSS_P_CONTAINER_NAME]={F(container_name)},[CSS_P_CONTAIN]={F(contain)},
    [CSS_P_SCROLLBAR_WIDTH]={F(scrollbar_width)},[CSS_P_SCROLL_BEHAVIOR]={F(scroll_behavior)},[CSS_P_RESIZE]={F(resize)},[CSS_P_UNICODE_BIDI]={F(unicode_bidi)},[CSS_P_BOX_BREAK]={F(box_break)},[CSS_P_SHAPE_OUTSIDE]={F(shape_outside)},[CSS_P_SHAPE_MARGIN]={F(shape_margin)},[CSS_P_SHAPE_THRESHOLD]={F(shape_threshold)},[CSS_P_CONTENT_VISIBILITY]={F(content_visibility)},
};
#undef G
#undef F
css_field_t css_field(int p,int *type){if(type)*type=props[p].type;return fields[p];}
/* ---- names ---- */
enum { SH_MARGIN=CSS_LONGHANDS, SH_PADDING, SH_INSET, SH_MARGIN_BLOCK, SH_MARGIN_INLINE, SH_PADDING_BLOCK, SH_PADDING_INLINE, SH_INSET_BLOCK, SH_INSET_INLINE,
    SH_BORDER, SH_BORDER_TOP, SH_BORDER_RIGHT, SH_BORDER_BOTTOM, SH_BORDER_LEFT, SH_BORDER_BLOCK, SH_BORDER_INLINE, SH_BORDER_WIDTH, SH_BORDER_STYLE, SH_BORDER_COLOR,
    SH_BORDER_BLOCK_WIDTH, SH_BORDER_BLOCK_STYLE, SH_BORDER_BLOCK_COLOR, SH_BORDER_INLINE_WIDTH, SH_BORDER_INLINE_STYLE, SH_BORDER_INLINE_COLOR,
    SH_RADIUS, SH_OUTLINE, SH_BACKGROUND, SH_MASK, SH_BG_X, SH_BG_Y, SH_FONT, SH_FLEX, SH_FLOW, SH_GAP, SH_OVERFLOW, SH_PLACE_CONTENT, SH_PLACE_ITEMS, SH_PLACE_SELF,
    SH_GRID_ROW, SH_GRID_COLUMN, SH_GRID_AREA, SH_GRID_TEMPLATE, SH_GRID, SH_LIST_STYLE, SH_DECORATION, SH_COLUMNS, SH_COLUMN_RULE, SH_CONTAINER, SH_FONT_VARIANT, SH_TEXT_STROKE, SH_ALL,
    SH_TRANSITION_PART, SH_ANIMATION_PART, SH_END };
#define P(x) CSS_P_##x
#define SIDES(a) P(a##_TOP),P(a##_RIGHT),P(a##_BOTTOM),P(a##_LEFT)
#define EDGE(side) P(BORDER_##side##_WIDTH),P(BORDER_##side##_STYLE),P(BORDER_##side##_COLOR)
typedef struct {const char *name;int id;short list[13];} shorthand_t; /* list ends with -1 */
#define L(...) {__VA_ARGS__,-1}
static const shorthand_t shorthands[]={
    {"margin",SH_MARGIN,L(SIDES(MARGIN))},{"padding",SH_PADDING,L(SIDES(PADDING))},{"inset",SH_INSET,L(P(TOP),P(RIGHT),P(BOTTOM),P(LEFT))},
    {"margin-block",SH_MARGIN_BLOCK,L(P(MARGIN_TOP),P(MARGIN_BOTTOM))},{"margin-inline",SH_MARGIN_INLINE,L(P(MARGIN_LEFT),P(MARGIN_RIGHT))},
    {"padding-block",SH_PADDING_BLOCK,L(P(PADDING_TOP),P(PADDING_BOTTOM))},{"padding-inline",SH_PADDING_INLINE,L(P(PADDING_LEFT),P(PADDING_RIGHT))},
    {"inset-block",SH_INSET_BLOCK,L(P(TOP),P(BOTTOM))},{"inset-inline",SH_INSET_INLINE,L(P(LEFT),P(RIGHT))},
    {"border",SH_BORDER,L(EDGE(TOP),EDGE(RIGHT),EDGE(BOTTOM),EDGE(LEFT))},{"border-top",SH_BORDER_TOP,L(EDGE(TOP))},{"border-right",SH_BORDER_RIGHT,L(EDGE(RIGHT))},{"border-bottom",SH_BORDER_BOTTOM,L(EDGE(BOTTOM))},{"border-left",SH_BORDER_LEFT,L(EDGE(LEFT))},
    {"border-block",SH_BORDER_BLOCK,L(EDGE(TOP),EDGE(BOTTOM))},{"border-inline",SH_BORDER_INLINE,L(EDGE(LEFT),EDGE(RIGHT))},
    {"border-width",SH_BORDER_WIDTH,L(P(BORDER_TOP_WIDTH),P(BORDER_RIGHT_WIDTH),P(BORDER_BOTTOM_WIDTH),P(BORDER_LEFT_WIDTH))},{"border-style",SH_BORDER_STYLE,L(P(BORDER_TOP_STYLE),P(BORDER_RIGHT_STYLE),P(BORDER_BOTTOM_STYLE),P(BORDER_LEFT_STYLE))},{"border-color",SH_BORDER_COLOR,L(P(BORDER_TOP_COLOR),P(BORDER_RIGHT_COLOR),P(BORDER_BOTTOM_COLOR),P(BORDER_LEFT_COLOR))},
    {"border-block-width",SH_BORDER_BLOCK_WIDTH,L(P(BORDER_TOP_WIDTH),P(BORDER_BOTTOM_WIDTH))},{"border-block-style",SH_BORDER_BLOCK_STYLE,L(P(BORDER_TOP_STYLE),P(BORDER_BOTTOM_STYLE))},{"border-block-color",SH_BORDER_BLOCK_COLOR,L(P(BORDER_TOP_COLOR),P(BORDER_BOTTOM_COLOR))},
    {"border-inline-width",SH_BORDER_INLINE_WIDTH,L(P(BORDER_LEFT_WIDTH),P(BORDER_RIGHT_WIDTH))},{"border-inline-style",SH_BORDER_INLINE_STYLE,L(P(BORDER_LEFT_STYLE),P(BORDER_RIGHT_STYLE))},{"border-inline-color",SH_BORDER_INLINE_COLOR,L(P(BORDER_LEFT_COLOR),P(BORDER_RIGHT_COLOR))},
    {"border-radius",SH_RADIUS,L(P(RADIUS_TL),P(RADIUS_TR),P(RADIUS_BR),P(RADIUS_BL))},{"outline",SH_OUTLINE,L(P(OUTLINE_WIDTH),P(OUTLINE_STYLE),P(OUTLINE_COLOR))},
    {"background",SH_BACKGROUND,L(P(BG_COLOR),P(BG_IMAGE),P(BG_POSITION),P(BG_SIZE),P(BG_REPEAT),P(BG_ATTACHMENT),P(BG_ORIGIN),P(BG_CLIP))},{"mask",SH_MASK,L(P(MASK_IMAGE),P(MASK_POSITION),P(MASK_SIZE),P(MASK_REPEAT))},
    {"background-position-x",SH_BG_X,L(P(BG_POSITION))},{"background-position-y",SH_BG_Y,L(P(BG_POSITION))},
    {"font",SH_FONT,L(P(FONT_STYLE),P(FONT_CAPS),P(FONT_WEIGHT),P(FONT_SIZE),P(LINE_HEIGHT),P(FONT_FAMILY))},{"font-variant",SH_FONT_VARIANT,L(P(FONT_CAPS))},
    {"flex",SH_FLEX,L(P(FLEX_GROW),P(FLEX_SHRINK),P(FLEX_BASIS))},{"flex-flow",SH_FLOW,L(P(FLEX_DIRECTION),P(FLEX_WRAP))},{"gap",SH_GAP,L(P(ROW_GAP),P(COLUMN_GAP))},{"grid-gap",SH_GAP,L(P(ROW_GAP),P(COLUMN_GAP))},{"overflow",SH_OVERFLOW,L(P(OVERFLOW_X),P(OVERFLOW_Y))},
    {"place-content",SH_PLACE_CONTENT,L(P(ALIGN_CONTENT),P(JUSTIFY_CONTENT))},{"place-items",SH_PLACE_ITEMS,L(P(ALIGN_ITEMS),P(JUSTIFY_ITEMS))},{"place-self",SH_PLACE_SELF,L(P(ALIGN_SELF),P(JUSTIFY_SELF))},
    {"grid-row",SH_GRID_ROW,L(P(GRID_ROW_START),P(GRID_ROW_END))},{"grid-column",SH_GRID_COLUMN,L(P(GRID_COLUMN_START),P(GRID_COLUMN_END))},{"grid-area",SH_GRID_AREA,L(P(GRID_ROW_START),P(GRID_COLUMN_START),P(GRID_ROW_END),P(GRID_COLUMN_END))},
    {"grid-template",SH_GRID_TEMPLATE,L(P(GRID_ROWS),P(GRID_COLUMNS),P(GRID_AREAS))},{"grid",SH_GRID,L(P(GRID_ROWS),P(GRID_COLUMNS),P(GRID_AREAS),P(GRID_AUTO_ROWS),P(GRID_AUTO_COLUMNS),P(GRID_FLOW))},
    {"list-style",SH_LIST_STYLE,L(P(LIST_TYPE),P(LIST_POSITION),P(LIST_IMAGE))},{"text-decoration",SH_DECORATION,L(P(DECORATION_LINE),P(DECORATION_STYLE),P(DECORATION_COLOR),P(DECORATION_THICKNESS))},
    {"columns",SH_COLUMNS,L(P(COLUMN_WIDTH),P(COLUMN_COUNT))},{"column-rule",SH_COLUMN_RULE,L(P(COLUMN_RULE_WIDTH),P(COLUMN_RULE_STYLE),P(COLUMN_RULE_COLOR))},{"container",SH_CONTAINER,L(P(CONTAINER_NAME),P(CONTAINER_TYPE))},{"-webkit-text-stroke",SH_TEXT_STROKE,L(P(TEXT_STROKE_WIDTH),P(TEXT_STROKE_COLOR))},{"all",SH_ALL,{-1}},
};
/* Other names, logical ones among them. swap: left and right change places in right-to-left text. */
static const struct {const char *name;short prop;uint8_t swap;} aliases[]={
    {"margin-block-start",P(MARGIN_TOP),0},{"margin-block-end",P(MARGIN_BOTTOM),0},{"margin-inline-start",P(MARGIN_LEFT),1},{"margin-inline-end",P(MARGIN_RIGHT),1},
    {"padding-block-start",P(PADDING_TOP),0},{"padding-block-end",P(PADDING_BOTTOM),0},{"padding-inline-start",P(PADDING_LEFT),1},{"padding-inline-end",P(PADDING_RIGHT),1},
    {"margin-start",P(MARGIN_LEFT),1},{"margin-end",P(MARGIN_RIGHT),1},{"padding-start",P(PADDING_LEFT),1},{"padding-end",P(PADDING_RIGHT),1},
    {"inset-block-start",P(TOP),0},{"inset-block-end",P(BOTTOM),0},{"inset-inline-start",P(LEFT),1},{"inset-inline-end",P(RIGHT),1},
    {"inline-size",P(WIDTH),0},{"block-size",P(HEIGHT),0},{"min-inline-size",P(MIN_WIDTH),0},{"min-block-size",P(MIN_HEIGHT),0},{"max-inline-size",P(MAX_WIDTH),0},{"max-block-size",P(MAX_HEIGHT),0},
    {"border-block-start-width",P(BORDER_TOP_WIDTH),0},{"border-block-end-width",P(BORDER_BOTTOM_WIDTH),0},{"border-inline-start-width",P(BORDER_LEFT_WIDTH),1},{"border-inline-end-width",P(BORDER_RIGHT_WIDTH),1},
    {"border-block-start-style",P(BORDER_TOP_STYLE),0},{"border-block-end-style",P(BORDER_BOTTOM_STYLE),0},{"border-inline-start-style",P(BORDER_LEFT_STYLE),1},{"border-inline-end-style",P(BORDER_RIGHT_STYLE),1},
    {"border-block-start-color",P(BORDER_TOP_COLOR),0},{"border-block-end-color",P(BORDER_BOTTOM_COLOR),0},{"border-inline-start-color",P(BORDER_LEFT_COLOR),1},{"border-inline-end-color",P(BORDER_RIGHT_COLOR),1},
    {"border-block-start",SH_BORDER_TOP,0},{"border-block-end",SH_BORDER_BOTTOM,0},{"border-inline-start",SH_BORDER_LEFT,1},{"border-inline-end",SH_BORDER_RIGHT,1},
    {"border-start-start-radius",P(RADIUS_TL),1},{"border-start-end-radius",P(RADIUS_TR),1},{"border-end-end-radius",P(RADIUS_BR),1},{"border-end-start-radius",P(RADIUS_BL),1},
    {"word-wrap",P(OVERFLOW_WRAP),0},{"-webkit-border-image",P(BORDER_IMAGE),0},{"grid-row-gap",P(ROW_GAP),0},{"grid-column-gap",P(COLUMN_GAP),0},{"line-clamp",P(LINE_CLAMP),0},{"text-wrap-mode",P(TEXT_WRAP),0},{"text-wrap-style",P(TEXT_WRAP),0},
    {"page-break-inside",P(BREAK_INSIDE),0},{"page-break-before",P(BREAK_BEFORE),0},{"page-break-after",P(BREAK_AFTER),0},{"overflow-block",P(OVERFLOW_Y),0},{"overflow-inline",P(OVERFLOW_X),0},{"white-space-collapse",P(WHITE_SPACE),0},
    {"-webkit-column-break-before",P(BREAK_BEFORE),0},{"-webkit-column-break-after",P(BREAK_AFTER),0},{"-webkit-column-break-inside",P(BREAK_INSIDE),0},
    {"-webkit-margin-before",P(MARGIN_TOP),0},{"-webkit-margin-after",P(MARGIN_BOTTOM),0},{"-webkit-padding-before",P(PADDING_TOP),0},{"-webkit-padding-after",P(PADDING_BOTTOM),0},
    {"-webkit-logical-width",P(WIDTH),0},{"-webkit-logical-height",P(HEIGHT),0},{"-webkit-min-logical-width",P(MIN_WIDTH),0},{"-webkit-min-logical-height",P(MIN_HEIGHT),0},{"-webkit-max-logical-width",P(MAX_WIDTH),0},{"-webkit-max-logical-height",P(MAX_HEIGHT),0},
    {"-webkit-border-before",SH_BORDER_TOP,0},{"-webkit-border-after",SH_BORDER_BOTTOM,0},{"-webkit-border-start",SH_BORDER_LEFT,1},{"-webkit-border-end",SH_BORDER_RIGHT,1},
    {"-webkit-border-before-width",P(BORDER_TOP_WIDTH),0},{"-webkit-border-after-width",P(BORDER_BOTTOM_WIDTH),0},{"-webkit-border-start-width",P(BORDER_LEFT_WIDTH),1},{"-webkit-border-end-width",P(BORDER_RIGHT_WIDTH),1},
    {"-webkit-border-before-style",P(BORDER_TOP_STYLE),0},{"-webkit-border-after-style",P(BORDER_BOTTOM_STYLE),0},{"-webkit-border-start-style",P(BORDER_LEFT_STYLE),1},{"-webkit-border-end-style",P(BORDER_RIGHT_STYLE),1},
    {"-webkit-border-before-color",P(BORDER_TOP_COLOR),0},{"-webkit-border-after-color",P(BORDER_BOTTOM_COLOR),0},{"-webkit-border-start-color",P(BORDER_LEFT_COLOR),1},{"-webkit-border-end-color",P(BORDER_RIGHT_COLOR),1},
    {"transition-property",SH_TRANSITION_PART,0},{"transition-duration",SH_TRANSITION_PART,0},{"transition-delay",SH_TRANSITION_PART,0},{"transition-timing-function",SH_TRANSITION_PART,0},
    {"animation-name",SH_ANIMATION_PART,0},{"animation-duration",SH_ANIMATION_PART,0},{"animation-delay",SH_ANIMATION_PART,0},{"animation-timing-function",SH_ANIMATION_PART,0},{"animation-iteration-count",SH_ANIMATION_PART,0},{"animation-direction",SH_ANIMATION_PART,0},{"animation-fill-mode",SH_ANIMATION_PART,0},{"animation-play-state",SH_ANIMATION_PART,0},
};
static short hash_heads[512],hash_next[CSS_LONGHANDS+192];static uint8_t hash_ready; /* value: index+1 of entry */
#define ENTRIES_SHORT (sizeof(shorthands)/sizeof(*shorthands))
#define ENTRIES_ALIAS (sizeof(aliases)/sizeof(*aliases))
static const char *entry_name(unsigned i){
    if(i<CSS_LONGHANDS)return props[i].name;
    i-=CSS_LONGHANDS;if(i<ENTRIES_SHORT)return shorthands[i].name;
    return aliases[i-ENTRIES_SHORT].name;
}
static void hash_build(void){
    /* Two threads may both build it: they write the same values. */
    if(__atomic_load_n(&hash_ready,__ATOMIC_ACQUIRE))return;
    static uint8_t lock;
    while(__atomic_test_and_set(&lock,__ATOMIC_ACQUIRE)){}
    if(!hash_ready){
        unsigned n=CSS_LONGHANDS+ENTRIES_SHORT+ENTRIES_ALIAS;
        for(unsigned i=0;i<n&&i<sizeof(hash_next)/sizeof(*hash_next);i++){const char *s=entry_name(i);unsigned h=web_hash(s,strlen(s))&511;hash_next[i]=hash_heads[h];hash_heads[h]=(short)(i+1);}
        __atomic_store_n(&hash_ready,1,__ATOMIC_RELEASE);
    }
    __atomic_clear(&lock,__ATOMIC_RELEASE);
}
const char *css_known_name(unsigned i){return i<CSS_LONGHANDS+ENTRIES_SHORT+ENTRIES_ALIAS?entry_name(i):NULL;}
static int lookup(const char *s,size_t n,int *swap,const shorthand_t **sh,int *alias){
    _Static_assert(CSS_LONGHANDS+ENTRIES_SHORT+ENTRIES_ALIAS<=sizeof(hash_next)/sizeof(*hash_next),"hash_next");
    hash_build();*swap=0;*sh=NULL;*alias=-1;
    for(int i=hash_heads[web_hash_lower(s,n)&511];i;i=hash_next[i-1]){
        unsigned k=(unsigned)i-1;if(!css_word(s,n,entry_name(k)))continue;
        if(k<CSS_LONGHANDS)return (int)k;
        k-=CSS_LONGHANDS;if(k<ENTRIES_SHORT){*sh=&shorthands[k];return shorthands[k].id;}
        k-=ENTRIES_SHORT;*swap=aliases[k].swap;*alias=(int)k;int p=aliases[k].prop;
        if(p>=CSS_LONGHANDS)for(unsigned j=0;j<ENTRIES_SHORT;j++)if(shorthands[j].id==p)*sh=&shorthands[j];
        return p;
    }
    return -1;
}
static int find(const char *s,size_t n,int *swap,const shorthand_t **sh,int *alias){
    int p=lookup(s,n,swap,sh,alias);
    if(p<0&&n>4&&s[0]=='-'){
        size_t k=!strncasecmp(s,"-webkit-",8)?8:!strncasecmp(s,"-moz-",5)?5:!strncasecmp(s,"-ms-",4)?4:0;
        if(k&&n>k)p=lookup(s+k,n-k,swap,sh,alias);
    }else if(p<0&&css_word(s,n,"line-clamp"))p=P(LINE_CLAMP);
    return p;
}
int css_find_property(const char *s,size_t n){int swap,alias;const shorthand_t *sh;return find(s,n,&swap,&sh,&alias);}
int css_property_known(const char *s,size_t n){int swap,alias;const shorthand_t *sh;return lookup(s,n,&swap,&sh,&alias)>=0;}
void css_canonical(const char **name,size_t *n,const char **v,size_t *z){
    static const struct {const char *from,*to,*always;} other[]={
        {"page-break-before","break-before","page"},{"page-break-after","break-after","page"},{"page-break-inside","break-inside",NULL},{"-webkit-column-break-before","break-before","column"},{"-webkit-column-break-after","break-after","column"},{"-webkit-column-break-inside","break-inside",NULL},
        {"word-wrap","overflow-wrap",NULL},{"grid-gap","gap",NULL},{"grid-row-gap","row-gap",NULL},{"grid-column-gap","column-gap",NULL},{"line-clamp","-webkit-line-clamp",NULL}};
    for(size_t i=0;i<sizeof(other)/sizeof(*other);i++)if(css_word(*name,*n,other[i].from)){
        *name=other[i].to;*n=strlen(*name);if(v&&other[i].always&&css_word(*v,*z,"always")){*v=other[i].always;*z=strlen(*v);}
        return;
    }
    if(*n>8&&!strncasecmp(*name,"-webkit-",8)&&!css_property_known(*name,*n)){
        int k=css_kept_find(*name,*n);if(k<0?css_property_known(*name+8,*n-8):strncmp(css_kept_name((unsigned)k,NULL),"-webkit-",8)!=0){*name+=8;*n-=8;}
    }
}
int css_tidy_how(int p){
    if(p>=CSS_LONGHANDS)switch(p){
        case SH_FONT:case SH_GRID_ROW:case SH_GRID_COLUMN:case SH_GRID_AREA:case SH_ANIMATION_PART:case SH_CONTAINER:return 0;
        case SH_GRID_TEMPLATE:case SH_GRID:case SH_BACKGROUND:case SH_MASK:case SH_LIST_STYLE:return CSS_TIDY_LENGTHS;
        case SH_FLEX:case SH_TRANSITION_PART:case SH_FLOW:return CSS_TIDY_LOWER;
        default:return CSS_TIDY_LOWER|CSS_TIDY_LENGTHS;
    }
    if(p<0)return CSS_TIDY_LOWER;
    switch(props[p].type){
    case CSS_TYPE_FAMILY:case CSS_TYPE_GRID_LINE:case CSS_TYPE_AREAS:case CSS_TYPE_ANIMATION:case CSS_TYPE_COUNTER:case CSS_TYPE_CONTENT:case CSS_TYPE_IDENT:case CSS_TYPE_PAINT:case CSS_TYPE_ANY:return 0;
    case CSS_TYPE_TRACKS:return CSS_TIDY_LENGTHS;
    case CSS_TYPE_LEN:case CSS_TYPE_LEN_AUTO:case CSS_TYPE_LEN_POS:case CSS_TYPE_SIZE:case CSS_TYPE_MAX_SIZE:case CSS_TYPE_LINE_WIDTH:case CSS_TYPE_GAP:case CSS_TYPE_RADIUS:case CSS_TYPE_PAIR:case CSS_TYPE_POSITIONS:case CSS_TYPE_BG_SIZES:case CSS_TYPE_SHADOW:case CSS_TYPE_ORIGIN:case CSS_TYPE_TRANSLATE:case CSS_TYPE_SPACING:case CSS_TYPE_CLIP:return CSS_TIDY_LOWER|CSS_TIDY_LENGTHS;
    default:return CSS_TIDY_LOWER;
    }
}
const short *css_shorthand_list(int id){
    if(id==SH_TRANSITION_PART){static const short l[]={P(TRANSITION),-1};return l;}
    if(id==SH_ANIMATION_PART){static const short l[]={P(ANIMATION),-1};return l;}
    for(unsigned j=0;j<ENTRIES_SHORT;j++)if(shorthands[j].id==id)return shorthands[j].list;
    return NULL;
}
/* ---- values ---- */
static const css_env_t none={.em=16,.rem=16,.vw=1024,.vh=768,.current=0xff000000u};
/* Does the text depend on the element: relative units, currentColor, light-dark()? */
static int relative(css_cur_t c){
    for(css_tok_t t=css_next(&c);t.t!=CSS_T_END;t=css_next(&c)){
        if(css_is(&t,"currentcolor")||css_is(&t,"light-dark"))return 1;
        if(t.t==CSS_T_DIM&&!css_word(t.unit,t.unit_n,"px")&&!css_word(t.unit,t.unit_n,"deg")&&!css_word(t.unit,t.unit_n,"s")&&!css_word(t.unit,t.unit_n,"ms")&&!css_word(t.unit,t.unit_n,"fr"))return 1;
    }
    return 0;
}
/* The initial colour of these is currentColor, so a shadow without one is relative too. */
static int structure(int p,css_cur_t *c,web_arena_t *a,const char *base,css_value_t *v){
    css_skip_ws(c);css_cur_t at=*c;const void *out;web_arena_t scratch={0};
    int type=props[p].type;const char *words=type==CSS_TYPE_CONTENT?props[P(LIST_TYPE)].words:type==CSS_TYPE_COUNTER&&p==P(COUNTER_INCREMENT)?"1":props[p].words;
    css_env_t e=none;
    css_cur_t whole=*c;int text=relative(whole)||type==CSS_TYPE_SHADOW||type==CSS_TYPE_FILTER||type==CSS_TYPE_BORDER_IMAGE;
    web_arena_t *to=text?&scratch:a;e.arena=to;
    int ok=css_read_structure(type,words,c,&e,to,base,&out);
    web_arena_free(&scratch);
    if(!ok)return 0;
    if(text){v->t=CSS_V_TEXT;v->p=at.p;v->len=(size_t)(c->p-at.p);v->base=base;}
    else{v->t=CSS_V_PTR;v->p=out;}
    return 1;
}
static int color_value(css_cur_t *c,css_value_t *v){
    css_skip_ws(c);css_cur_t at=*c;int dynamic;
    if(!css_read_color(c,&none,&v->color,&dynamic)){*c=at;return 0;}
    if(dynamic){v->t=CSS_V_TEXT;v->p=at.p;v->len=(size_t)(c->p-at.p);}else v->t=CSS_V_COLOR;
    return 1;
}
static int length_value(css_cur_t *c,css_value_t *v,int negative){
    css_cur_t back=*c;int kind;
    if(!css_read_number(c,NULL,&kind,v))return 0;
    if(kind==0&&v->n==0){*v=(css_value_t){.t=CSS_V_LEN};return 1;}
    if(kind!=1||(!negative&&!v->kind&&v->n<0)){*c=back;return 0;}
    return 1;
}
static int family(css_cur_t *c,web_arena_t *a,css_value_t *v){ /* "a,b,c" without quotes */
    char out[512];size_t at=0;
    do{
        css_tok_t t=css_next_solid(c);size_t start=at;
        if(at&&at+2<sizeof(out))out[at++]=',';
        if(t.t==CSS_T_STRING)at+=css_unescape(t.s,t.n,out+at,sizeof(out)-at);
        else if(t.t==CSS_T_IDENT){
            at+=css_unescape(t.s,t.n,out+at,sizeof(out)-at);
            for(;;){css_cur_t k=*c;t=css_next_solid(&k);if(t.t!=CSS_T_IDENT)break;*c=k;if(at+t.n+2>=sizeof(out))break;out[at++]=' ';at+=css_unescape(t.s,t.n,out+at,sizeof(out)-at);}
        }else return 0;
        if(at+8>=sizeof(out)){at=start;break;}
    }while(css_delim(c,','));
    /* A cut list still ends the declaration. */
    while(!css_end(*c)){css_cur_t k=*c;css_next(&k);if(k.p==c->p)break;*c=k;}
    if(!at)return 0;
    v->t=CSS_V_PTR;v->p=web_arena_strndup(a,out,at);return v->p!=NULL;
}
static int word_index(css_cur_t *c,const char *words){
    css_cur_t k=*c;css_tok_t t=css_next_solid(&k);int w=css_keyword(&t,words);if(w>=0)*c=k;return w;
}
static int kw(css_value_t *v,int k){v->t=CSS_V_KW;v->kw=k;return k>=0;}
static const char size_words[]="auto|none|normal|min-content|max-content|fit-content|content|-webkit-fill-available|stretch|-moz-min-content|-moz-max-content|-moz-fit-content|-webkit-fit-content|-webkit-max-content|-webkit-min-content";
static const uint8_t size_kinds[]={CSS_AUTO,CSS_NONE,CSS_NORMAL,CSS_MIN_CONTENT,CSS_MAX_CONTENT,CSS_FIT_CONTENT,CSS_CONTENT,0,0,CSS_MIN_CONTENT,CSS_MAX_CONTENT,CSS_FIT_CONTENT,CSS_FIT_CONTENT,CSS_MAX_CONTENT,CSS_MIN_CONTENT};
static int length_word(int k,css_value_t *v,unsigned allowed){ /* bits of CSS_AUTO... */
    if(k==7||k==8){if(!(allowed&(1u<<CSS_MIN_CONTENT)))return 0;*v=(css_value_t){.t=CSS_V_LEN,.unit=20,.n=100};return 1;} /* stretch is 100% */
    return k>=0&&(allowed&(1u<<size_kinds[k]))?kw(v,size_kinds[k]):0;
}
static int parse_value(int p,css_cur_t *c,web_arena_t *a,const char *base,css_value_t *v){
    const prop_t *d=&props[p];*v=(css_value_t){0};int kind,w;css_cur_t back=*c;
    enum {INTRINSIC=1<<CSS_MIN_CONTENT|1<<CSS_MAX_CONTENT|1<<CSS_FIT_CONTENT};
    switch(d->type){
    case CSS_TYPE_KW:
        w=word_index(c,d->words);
        if(p==P(LIST_TYPE)&&w<0){css_tok_t t=css_next_solid(c);if(t.t==CSS_T_STRING){v->p=css_dup(a,t.s,t.n);return kw(v,CSS_LIST_STRING);}if(t.t==CSS_T_IDENT&&css_end(*c))return kw(v,CSS_LIST_DECIMAL);return 0;}
        if(p==P(POSITION)&&w==5)w=CSS_STICKY;
        if((p==P(OVERFLOW_X)||p==P(OVERFLOW_Y))&&w==5)w=CSS_OVERFLOW_AUTO;
        if(p==P(TEXT_ALIGN)&&w>=7)w=w==7?CSS_TA_CENTER|CSS_TA_BLOCKS:w==8?CSS_TA_LEFT|CSS_TA_BLOCKS:w==9?CSS_TA_RIGHT|CSS_TA_BLOCKS:CSS_TA_HEADER;
        return kw(v,w);
    case CSS_TYPE_DISPLAY:
        w=word_index(c,d->words);
        if(w>=0){
            if(css_end(*c))return kw(v,w);
            int w2=word_index(c,d->words);if(w2<0)w2=css_take(c,"flow")?-2:-1; /* "inline flex", "block flow" */
            if(w2==-2)return kw(v,w);
            return (w==CSS_D_INLINE||w==CSS_D_BLOCK)&&w2>=0?kw(v,w==CSS_D_BLOCK?w2:w2==CSS_D_FLEX?CSS_D_INLINE_FLEX:w2==CSS_D_GRID?CSS_D_INLINE_GRID:w2==CSS_D_TABLE?CSS_D_INLINE_TABLE:CSS_D_INLINE_BLOCK):0;
        }
        return css_take(c,"-ms-flexbox")||css_take(c,"-webkit-flex")?kw(v,CSS_D_FLEX):css_take(c,"-webkit-inline-flex")?kw(v,CSS_D_INLINE_FLEX):css_take(c,"math")?kw(v,CSS_D_INLINE):0;
    case CSS_TYPE_ALIGN:
        css_take(c,"safe");css_take(c,"unsafe");css_take(c,"legacy");css_take(c,"first");css_take(c,"last");
        w=word_index(c,d->words);return w<0&&css_end(*c)&&p==P(JUSTIFY_ITEMS)?kw(v,CSS_A_NORMAL):kw(v,w);
    case CSS_TYPE_CURSOR:
        while(!css_end(*c)){w=word_index(c,d->words);if(w>=0)return kw(v,w);css_tok_t t=css_next_solid(c);if(t.t==CSS_T_FUNC)css_block(c,')');else if(t.t==CSS_T_IDENT)return kw(v,0);}
        return 0;
    case CSS_TYPE_COLOR:return color_value(c,v);
    case CSS_TYPE_COLOR_AUTO:return css_take(c,"auto")?kw(v,0):color_value(c,v);
    case CSS_TYPE_LEN:return length_value(c,v,1);
    case CSS_TYPE_LEN_AUTO:return css_take(c,"auto")||css_take(c,"from-font")?kw(v,CSS_AUTO):length_value(c,v,1);
    case CSS_TYPE_LEN_POS:return length_value(c,v,0);
    case CSS_TYPE_SIZE:case CSS_TYPE_MAX_SIZE:
        w=word_index(c,size_words);if(w>=0)return length_word(w,v,INTRINSIC|(d->type==CSS_TYPE_MAX_SIZE?1u<<CSS_NONE:1u<<CSS_AUTO)|(p==P(FLEX_BASIS)?1u<<CSS_CONTENT:0));
        {css_cur_t k=*c;css_tok_t t=css_next_solid(&k);if(t.t==CSS_T_FUNC&&css_is(&t,"fit-content")){css_block(&k,')');*c=k;return kw(v,CSS_FIT_CONTENT);}}
        return length_value(c,v,0);
    case CSS_TYPE_GAP:return css_take(c,"normal")?kw(v,CSS_NORMAL):length_value(c,v,0);
    case CSS_TYPE_SPACING:if(css_take(c,"normal")){v->t=CSS_V_LEN;return 1;}return length_value(c,v,1);
    case CSS_TYPE_LINE_WIDTH:{
        w=word_index(c,"thin|medium|thick");if(w>=0){*v=(css_value_t){.t=CSS_V_LEN,.unit=1,.n=w==0?1:w==1?3:5};return 1;}
        return length_value(c,v,0);
    }
    case CSS_TYPE_NUM:return css_read_number(c,NULL,&kind,v)&&((kind==0&&v->n>=0)||p==P(TAB_SIZE));
    case CSS_TYPE_INT:return css_read_number(c,NULL,&kind,v)&&kind==0;
    case CSS_TYPE_INT_AUTO:if(css_take(c,"auto"))return kw(v,0);return css_read_number(c,NULL,&kind,v)&&kind==0;
    case CSS_TYPE_ALPHA:if(!css_read_number(c,NULL,&kind,v))return 0;if(kind==1&&v->unit==20&&!v->kind){v->t=CSS_V_NUM;v->n/=100;return 1;}return kind==0;
    case CSS_TYPE_FONT_SIZE:
        w=word_index(c,"xx-small|x-small|small|medium|large|x-large|xx-large|xxx-large|smaller|larger");
        if(w>=8){*v=(css_value_t){.t=CSS_V_LEN,.unit=2,.n=w==8?1/1.2:1.2};return 1;}
        if(w>=0){static const double px[]={9,10,13,16,18,24,32,48};*v=(css_value_t){.t=CSS_V_LEN,.unit=1,.n=px[w],.kw=1};return 1;}
        return length_value(c,v,0);
    case CSS_TYPE_FAMILY:return family(c,a,v);
    case CSS_TYPE_WEIGHT:
        w=word_index(c,"normal|bold|bolder|lighter");if(w>=2)return kw(v,w);
        if(w>=0){v->t=CSS_V_NUM;v->n=w?700:400;return 1;}
        return css_read_number(c,NULL,&kind,v)&&kind==0&&v->n>=1&&v->n<=1000;
    case CSS_TYPE_LINE_HEIGHT:
        if(css_take(c,"normal"))return kw(v,CSS_NORMAL);
        if(!css_read_number(c,NULL,&kind,v)||kind>1||(!v->kind&&v->n<0)){*c=back;return 0;}
        return 1;
    case CSS_TYPE_VALIGN:
        w=word_index(c,"baseline|sub|super|top|text-top|middle|bottom|text-bottom|-webkit-baseline-middle");
        if(w>=0)return kw(v,w==8?CSS_VA_MIDDLE:w);
        return length_value(c,v,1);
    case CSS_TYPE_DECORATION:{
        int bits=0,any=0;for(;;){w=word_index(c,"underline|overline|line-through|blink|none");if(w<0)break;any=1;if(w<3)bits|=1<<w;}
        return any?kw(v,bits):0;
    }
    case CSS_TYPE_RATIO:{
        int automatic=css_take(c,"auto");css_value_t b;v->t=CSS_V_NUM;
        if(css_end(*c)){if(!automatic)return 0;v->n=0;v->kw=1;return 1;}
        if(!css_read_number(c,NULL,&kind,v)||kind!=0||v->n<0)return 0;
        if(css_delim(c,'/')){if(!css_read_number(c,NULL,&kind,&b)||kind!=0||b.n<0)return 0;v->n=b.n>0?v->n/b.n:0;}
        automatic|=css_take(c,"auto");v->kw=automatic;return 1;
    }
    case CSS_TYPE_CLAMP:if(css_take(c,"none")){v->t=CSS_V_NUM;return 1;}return css_read_number(c,NULL,&kind,v)&&kind==0&&v->n>=1;
    case CSS_TYPE_FLOW:{
        int bits=0,any=0;for(;;){w=word_index(c,"row|column|dense");if(w<0)break;any=1;if(w)bits|=w;} /* 1 column, 2 dense */
        return any?kw(v,bits):0;
    }
    case CSS_TYPE_PAINT:{
        if(p==P(SCROLLBAR_COLOR)){if(css_take(c,"auto")){*v=(css_value_t){.t=CSS_V_PTR};return 1;}css_cur_t k=*c;css_color_t q;int now;if(!css_read_color(&k,NULL,&q,&now)||!css_read_color(&k,NULL,&q,&now)||!css_end(k))return 0;}
        css_skip_ws(c);css_cur_t at=*c;css_tok_t t=css_next_solid(c);if(t.t==CSS_T_END)return 0;
        if(t.t==CSS_T_FUNC)css_block(c,')');
        while(!css_end(*c)){css_tok_t n=css_next_solid(c);if(n.t==CSS_T_FUNC)css_block(c,')');}
        v->t=CSS_V_PTR;v->p=css_dup(a,at.p,(size_t)(c->p-at.p));return v->p!=NULL;
    }
    case CSS_TYPE_WILL:{ /* 1: makes a stacking context */
        int bits=0,any=0;for(;;){css_cur_t k=*c;css_tok_t t=css_next_solid(&k);if(t.t!=CSS_T_IDENT)break;*c=k;any=1;if(css_is(&t,"transform")||css_is(&t,"opacity")||css_is(&t,"filter"))bits=1;if(!css_delim(c,','))break;}
        return any?kw(v,bits):0;
    }
    case CSS_TYPE_CONTAIN:{
        int bits=0,any=0;for(;;){w=word_index(c,"none|layout|paint|size|style|content|strict|inline-size");if(w<0)break;any=1;bits|=w==1?1:w==2?2:w==5||w==6?3:0;}
        return any?kw(v,bits):0;
    }
    case CSS_TYPE_IDENT:{css_tok_t t=css_next_solid(c);if(t.t!=CSS_T_IDENT)return 0;v->t=CSS_V_PTR;v->p=css_is(&t,"none")?NULL:css_dup(a,t.s,t.n);while(css_peek(*c).t==CSS_T_IDENT)css_next_solid(c);return 1;}
    case CSS_TYPE_CONTENT:w=word_index(c,"normal|none");if(w>=0)return kw(v,w);return structure(p,c,a,base,v);
    case CSS_TYPE_ANY:while(css_next(c).t!=CSS_T_END){}v->t=CSS_V_NONE;return 1;
    default:return structure(p,c,a,base,v);
    }
}
/* ---- declarations ---- */
static int emit(css_decls_t *d,int prop,css_value_t v,int important,int swap){
    if(WEB_GROW(d->list,d->capacity,d->count+1))return 0;
    d->list[d->count++]=(css_decl_t){.prop=(uint16_t)prop,.important=(uint8_t)important,.logical=(uint8_t)swap,.v=v};return 1;
}
typedef struct {css_decls_t *d;css_cur_t c;int important,swap;} sh_t;
#define INITIAL ((css_value_t){.t=CSS_V_INITIAL})
static int put(sh_t *s,int prop,css_value_t v){return emit(s->d,prop,v,s->important,s->swap);}
static int value(sh_t *s,int prop,css_value_t *v){return parse_value(prop,&s->c,s->d->arena,s->d->base,v);}
static int try(sh_t *s,int prop,css_value_t *v){css_cur_t back=s->c;css_value_t x;if(!css_end(s->c)&&value(s,prop,&x)){*v=x;return 1;}s->c=back;return 0;}
static int sides(sh_t *s,const short *list,int n){ /* 1 to n values for n longhands */
    css_value_t v[4];int k=0;
    while(k<n&&!css_end(s->c)){if(!value(s,list[k],&v[k]))return 0;k++;}
    if(!k)return 0;
    if(n==2){if(k<2)v[1]=v[0];}
    else{if(k<2)v[1]=v[0];if(k<3)v[2]=v[0];if(k<4)v[3]=v[1];}
    for(int i=0;i<n;i++)if(!put(s,list[i],v[i]))return 0;
    return 1;
}
static int any_order(sh_t *s,const short *list,int n,css_value_t *v){ /* each at most once, the rest is initial */
    unsigned seen=0;
    for(int i=0;i<n;i++)v[i]=INITIAL;
    while(!css_end(s->c)){
        int i=0;for(;i<n;i++)if(!(seen&(1u<<i))&&try(s,list[i],&v[i])){seen|=1u<<i;break;}
        if(i==n)return 0;
    }
    return seen!=0;
}
static int border(sh_t *s,const short *list){ /* list: width style colour per edge */
    css_value_t v[3];if(!any_order(s,list,3,v))return 0;
    for(int i=0;list[i]>=0;i++)if(!put(s,list[i],v[i%3]))return 0;
    return 1;
}
static int radius(sh_t *s,const short *list){
    css_value_t v[2][4];int count[2]={0};
    for(int part=0;part<2;part++){
        while(count[part]<4){
            css_cur_t at=s->c;css_value_t x;int kind;
            if(!css_read_number(&s->c,NULL,&kind,&x)||(kind!=1&&!(kind==0&&x.n==0))){s->c=at;break;}
            css_skip_ws(&at);v[part][count[part]]=(css_value_t){.p=at.p,.len=(size_t)(s->c.p-at.p)};count[part]++;
        }
        if(!count[part])return 0;
        int n=count[part];if(n<2)v[part][1]=v[part][0];
        if(n<3)v[part][2]=v[part][0];
        if(n<4)v[part][3]=v[part][1];
        if(part||!css_delim(&s->c,'/'))break;
    }
    if(!css_end(s->c))return 0;
    for(int i=0;i<4;i++){
        const css_value_t *x=&v[0][i],*y=count[1]?&v[1][i]:x;
        char *t=web_arena_alloc(s->d->arena,x->len+y->len+2);if(!t)return 0;
        memcpy(t,x->p,x->len);t[x->len]=' ';memcpy(t+x->len+1,y->p,y->len);
        css_cur_t c={t,t+x->len+y->len+1};css_value_t r={0};
        if(!structure(list[i],&c,s->d->arena,NULL,&r)||!put(s,list[i],r))return 0;
    }
    return 1;
}
/* One comma-separated layer at a time; the longhand texts are rebuilt and parsed as lists. */
typedef struct {char s[2048];size_t n;} join_t;
static void join(join_t *j,int first,const char *s,size_t n){
    if(!first&&j->n+1<sizeof(j->s))j->s[j->n++]=',';
    if(j->n+n<sizeof(j->s)){memcpy(j->s+j->n,s,n);j->n+=n;}
}
static int background(sh_t *s,int mask){
    css_cur_t c=s->c;css_value_t color=INITIAL;join_t *j=web_arena_alloc(s->d->arena,8*sizeof(*j));int layer=0;
    char *images=web_arena_alloc(s->d->arena,(size_t)(c.end-c.p)+256);size_t used=0;
    if(!j||!images)return 0;
    enum {POS,SIZE,REPEAT,ATTACH,ORIGIN,CLIP};
    static const struct {int type,prop;const char *initial;} part[]={{POS,P(BG_POSITION),"0% 0%"},{SIZE,P(BG_SIZE),"auto"},{REPEAT,P(BG_REPEAT),"repeat"},{ATTACH,P(BG_ATTACHMENT),"scroll"},{ORIGIN,P(BG_ORIGIN),"padding-box"},{CLIP,P(BG_CLIP),"border-box"}};
    for(;;layer++){
        unsigned seen=0;int image=0,boxes=0,last=1;
        while(!css_end(c)){
            if(css_peek(c).t==CSS_T_DELIM&&css_peek(c).c==','){css_delim(&c,',');last=0;break;}
            css_skip_ws(&c);css_cur_t at=c;css_value_t v;web_arena_t scratch={0};css_env_t e=none;e.arena=&scratch;css_image_t img;
            int ok=0;
            if(!image&&css_read_image(&c,&e,&scratch,NULL,&img)){ok=image=1;if(layer)images[used++]=',';memcpy(images+used,at.p,(size_t)(c.p-at.p));used+=(size_t)(c.p-at.p);}
            else c=at;
            if(!ok&&!mask&&!(seen&0x100)&&color_value(&c,&v)){ok=1;seen|=0x100;color=v;}
            if(!ok){
                css_len_t x,y;
                if(!(seen&1)&&css_read_position(&c,&e,&x,&y)){
                    ok=1;seen|=1;join(&j[POS],!layer,at.p,(size_t)(c.p-at.p));
                    if(css_delim(&c,'/')){
                        css_skip_ws(&c);css_cur_t z=c;
                        css_cur_t one=c;
                        /* One size only: stop in front of the comma. */
                        if(css_take(&one,"cover")||css_take(&one,"contain"))c=one;
                        else for(int i=0;i<2;i++){one=c;if(css_take(&one,"auto")||css_read_len(&one,&e,&x))c=one;else break;}
                        if(c.p==z.p)ok=0;
                        seen|=2;join(&j[SIZE],!layer,z.p,(size_t)(c.p-z.p));
                    }
                }else c=at;
            }
            if(!ok){
                css_cur_t k=c;css_tok_t t=css_next_solid(&k);
                static const char *const rep="repeat|no-repeat|repeat-x|repeat-y|space|round",*const att="scroll|fixed|local",*const box="padding-box|border-box|content-box|text|no-clip|border-area";
                if(css_keyword(&t,rep)>=0&&!(seen&4)){
                    c=k;t=css_next_solid(&k);if(css_keyword(&t,rep)>=0)c=k;
                    ok=1;seen|=4;join(&j[REPEAT],!layer,at.p,(size_t)(c.p-at.p));
                }else if(css_keyword(&t,att)>=0&&!(seen&8)){c=k;ok=1;seen|=8;join(&j[ATTACH],!layer,at.p,(size_t)(c.p-at.p));}
                else if(css_keyword(&t,box)>=0&&boxes<2){
                    c=k;ok=1;int text=css_is(&t,"text");
                    if(!boxes&&!text){join(&j[ORIGIN],!layer,t.s,t.n);join(&j[CLIP],!layer,t.s,t.n);seen|=48;}
                    else{ /* the second one is the clip */
                        if(boxes){while(j[CLIP].n&&j[CLIP].s[j[CLIP].n-1]!=',')j[CLIP].n--;join(&j[CLIP],1,t.s,t.n);}
                        else{join(&j[CLIP],!layer,t.s,t.n);seen|=32;}
                    }
                    boxes++;
                }else if(mask&&t.t==CSS_T_IDENT){c=k;ok=1;} /* mask modes and composites */
            }
            web_arena_free(&scratch);
            if(!ok)return 0;
        }
        if(!image){if(layer)images[used++]=',';memcpy(images+used,"none",4);used+=4;}
        for(unsigned i=0;i<6;i++)if(!(seen&(1u<<part[i].type)))join(&j[part[i].type],!layer,part[i].initial,strlen(part[i].initial));
        if(last)break;
        if(layer>30)return 0;
    }
    css_value_t v;css_cur_t t={images,images+used};
    /* The list needs room for all commas; images was allocated with some. */
    int ip=mask?P(MASK_IMAGE):P(BG_IMAGE);
    if(!parse_value(ip,&t,s->d->arena,s->d->base,&v)||!put(s,ip,v))return 0;
    if(!mask&&!put(s,P(BG_COLOR),color))return 0;
    for(unsigned i=0;i<6;i++){
        int p=part[i].prop;if(mask){if(i>2)break;p=i==0?P(MASK_POSITION):i==1?P(MASK_SIZE):P(MASK_REPEAT);}
        join_t *x=&j[part[i].type];css_cur_t k={x->s,x->s+x->n};
        if(!parse_value(p,&k,s->d->arena,NULL,&v)||!put(s,p,v))return 0;
    }
    s->c=c;return 1;
}
static int font(sh_t *s){
    css_cur_t k=s->c;css_tok_t t=css_next_solid(&k);
    if(t.t==CSS_T_IDENT&&css_keyword(&t,"caption|icon|menu|message-box|small-caption|status-bar")>=0){
        css_value_t v={.t=CSS_V_PTR,.p="system-ui"};s->c=k;return put(s,P(FONT_FAMILY),v)&&put(s,P(FONT_SIZE),(css_value_t){.t=CSS_V_LEN,.unit=1,.n=13});
    }
    css_value_t style=INITIAL,caps=INITIAL,weight=INITIAL,size,line=INITIAL,fam;
    for(int i=0;i<4;i++){
        if(css_take(&s->c,"normal"))continue;
        css_value_t v;
        if(try(s,P(FONT_STYLE),&v)){style=v;continue;}
        if(try(s,P(FONT_CAPS),&v)){caps=v;continue;}
        css_cur_t back=s->c;
        if(try(s,P(FONT_WEIGHT),&v)){
            /* "0/0 a" is a size. */
            if(v.t==CSS_V_NUM&&css_peek(s->c).t==CSS_T_DELIM){s->c=back;break;}
            weight=v;continue;
        }
        css_cur_t z=s->c;css_tok_t stretch=css_next_solid(&z);
        if(css_keyword(&stretch,"condensed|expanded|semi-condensed|extra-condensed|semi-expanded")>=0){s->c=z;continue;}
        break;
    }
    if(!value(s,P(FONT_SIZE),&size))return 0;
    if(css_delim(&s->c,'/')&&!value(s,P(LINE_HEIGHT),&line))return 0;
    if(!value(s,P(FONT_FAMILY),&fam))return 0;
    return put(s,P(FONT_STYLE),style)&&put(s,P(FONT_CAPS),caps)&&put(s,P(FONT_WEIGHT),weight)&&put(s,P(FONT_SIZE),size)&&put(s,P(LINE_HEIGHT),line)&&put(s,P(FONT_FAMILY),fam);
}
static int flex(sh_t *s){
    css_value_t grow={.t=CSS_V_NUM,.n=1},shrink={.t=CSS_V_NUM,.n=1},basis={.t=CSS_V_LEN,.unit=20},v;int numbers=0,based=0;
    if(css_take(&s->c,"none")){grow.n=shrink.n=0;basis=(css_value_t){.t=CSS_V_KW,.kw=CSS_AUTO};}
    else while(!css_end(s->c)){
        css_cur_t back=s->c;int kind;
        if(numbers<2&&css_read_number(&s->c,NULL,&kind,&v)&&kind==0&&!(numbers&&v.n==0&&based==0&&numbers==2)){if(numbers++)shrink=v;else grow=v;continue;}
        s->c=back;if(based||!value(s,P(FLEX_BASIS),&basis))return 0;
        based=1;
    }
    if(!numbers&&!based&&grow.n!=0)return 0;
    return put(s,P(FLEX_GROW),grow)&&put(s,P(FLEX_SHRINK),shrink)&&put(s,P(FLEX_BASIS),basis);
}
static int grid_place(sh_t *s,const short *list){
    css_value_t v[4];int n=0,count=0;while(list[count]>=0)count++;
    do{if(n==count||!value(s,list[n],&v[n]))return 0;n++;}while(css_delim(&s->c,'/'));
    for(int i=n;i<count;i++){ /* a name is repeated, a number is not */
        int from=count==4?(i==3?1:0):0;
        const css_grid_line_t *g=v[from].t==CSS_V_PTR?v[from].p:NULL;
        v[i]=g&&g->name&&!g->line&&!g->span?v[from]:INITIAL;
    }
    for(int i=0;i<count;i++)if(!put(s,list[i],v[i]))return 0;
    return 1;
}
static int grid_template(sh_t *s,int whole){
    css_value_t rows=INITIAL,cols=INITIAL,areas=INITIAL,auto_rows=INITIAL,auto_cols=INITIAL,flow=INITIAL;
    css_cur_t c=s->c;int strings=0,slash=0;const char *at=NULL;
    {css_cur_t k=c;for(css_tok_t t=css_next(&k);t.t!=CSS_T_END;t=css_next(&k)){if(t.t==CSS_T_STRING)strings=1;if(t.t==CSS_T_FUNC)css_block(&k,')');if(t.t==CSS_T_DELIM&&t.c=='/'&&!at){at=t.s;slash=1;}}}
    web_arena_t *a=s->d->arena;const char *base=s->d->base;
    css_cur_t left={c.p,at?at:c.end},right={at?at+1:c.end,c.end};
    if(strings){
        size_t cap=(size_t)(left.end-left.p)*2+64;char *names=web_arena_alloc(a,cap),*heights=web_arena_alloc(a,cap);size_t nn=0,nh=0;
        if(!names||!heights)return 0;
        int pending=0;
        for(css_cur_t k=left;;){
            css_skip_ws(&k);css_cur_t from=k;css_tok_t t=css_next(&k);
            if(pending&&(t.t==CSS_T_STRING||t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c=='['))){memcpy(heights+nh," auto",5);nh+=5;pending=0;}
            if(t.t==CSS_T_END)break;
            if(t.t==CSS_T_STRING){size_t n=(size_t)(k.p-from.p);memcpy(names+nn,from.p,n);nn+=n;names[nn++]=' ';pending=1;continue;}
            if(t.t==CSS_T_FUNC)css_block(&k,')');
            else if(t.t==CSS_T_DELIM&&t.c=='[')css_block(&k,']');
            else pending=0;
            if(t.t==CSS_T_FUNC)pending=0;
            size_t n=(size_t)(k.p-from.p);if(nh+n+8>cap)return 0;
            heights[nh++]=' ';memcpy(heights+nh,from.p,n);nh+=n;
        }
        css_cur_t k={names,names+nn};if(!parse_value(P(GRID_AREAS),&k,a,base,&areas))return 0;
        k=(css_cur_t){heights,heights+nh};if(!parse_value(P(GRID_ROWS),&k,a,base,&rows)||!css_end(k))return 0;
    }else if(whole&&css_peek(left).t==CSS_T_IDENT){
        css_tok_t f=css_peek(left);
        if(css_is(&f,"auto-flow")||css_is(&f,"dense")){ /* rows: auto-flow */
            while(css_take(&left,"auto-flow")||css_take(&left,"dense")){}
            flow=(css_value_t){.t=CSS_V_KW,.kw=0};if(!css_end(left)&&!parse_value(P(GRID_AUTO_ROWS),&left,a,base,&auto_rows))return 0;
        }else if(!parse_value(P(GRID_ROWS),&left,a,base,&rows))return 0;
    }else if(!parse_value(P(GRID_ROWS),&left,a,base,&rows))return 0;
    if(slash){
        css_tok_t f=css_peek(right);
        if(whole&&(css_is(&f,"auto-flow")||css_is(&f,"dense"))){
            int dense=0;for(;;){if(css_take(&right,"auto-flow"))continue;if(css_take(&right,"dense")){dense=2;continue;}break;}
            flow=(css_value_t){.t=CSS_V_KW,.kw=1|dense};if(!css_end(right)&&!parse_value(P(GRID_AUTO_COLUMNS),&right,a,base,&auto_cols))return 0;
        }else if(!parse_value(P(GRID_COLUMNS),&right,a,base,&cols)||!css_end(right))return 0;
    }else if(!strings){css_cur_t k=c;if(!css_take(&k,"none"))return 0;}
    s->c.p=s->c.end;
    if(!put(s,P(GRID_ROWS),rows)||!put(s,P(GRID_COLUMNS),cols)||!put(s,P(GRID_AREAS),areas))return 0;
    return !whole||(put(s,P(GRID_AUTO_ROWS),auto_rows)&&put(s,P(GRID_AUTO_COLUMNS),auto_cols)&&put(s,P(GRID_FLOW),flow));
}
static int shorthand(sh_t *s,const shorthand_t *d){
    css_value_t v[4];const short *l=d->list;
    switch(d->id){
    case SH_MARGIN:case SH_PADDING:case SH_INSET:case SH_BORDER_WIDTH:case SH_BORDER_STYLE:case SH_BORDER_COLOR:return sides(s,l,4);
    case SH_MARGIN_INLINE:case SH_PADDING_INLINE:case SH_INSET_INLINE:case SH_BORDER_INLINE_WIDTH:case SH_BORDER_INLINE_STYLE:case SH_BORDER_INLINE_COLOR:s->swap=1;return sides(s,l,2);
    case SH_MARGIN_BLOCK:case SH_PADDING_BLOCK:case SH_INSET_BLOCK:case SH_BORDER_BLOCK_WIDTH:case SH_BORDER_BLOCK_STYLE:case SH_BORDER_BLOCK_COLOR:case SH_GAP:case SH_OVERFLOW:return sides(s,l,2);
    case SH_PLACE_CONTENT:case SH_PLACE_ITEMS:case SH_PLACE_SELF:return sides(s,l,2);
    case SH_BORDER_INLINE:s->swap=1;return border(s,l);
    case SH_BORDER:case SH_BORDER_TOP:case SH_BORDER_RIGHT:case SH_BORDER_BOTTOM:case SH_BORDER_LEFT:case SH_BORDER_BLOCK:return border(s,l);
    case SH_OUTLINE:case SH_COLUMN_RULE:if(!any_order(s,l,3,v))return 0;break;
    case SH_FLOW:case SH_COLUMNS:case SH_TEXT_STROKE:{
        if(d->id==SH_COLUMNS){while(css_take(&s->c,"auto")){}if(css_end(s->c)){v[0]=v[1]=INITIAL;break;}}
        if(!any_order(s,l,2,v))return 0;
        break;
    }
    case SH_DECORATION:if(!any_order(s,l,4,v))return 0;break;
    case SH_LIST_STYLE:{
        /* "none" is the type, or the image when the type is there. */
        v[0]=v[1]=v[2]=INITIAL;int none_=0,any=0;
        while(!css_end(s->c)){
            any=1;
            if(css_take(&s->c,"none")){none_++;continue;}
            if(try(s,l[1],&v[1]))continue;
            if(css_peek(s->c).t!=CSS_T_IDENT&&css_peek(s->c).t!=CSS_T_STRING){if(try(s,l[2],&v[2]))continue;return 0;}
            css_tok_t t=css_next_solid(&s->c);
            if(t.t==CSS_T_STRING)v[0]=(css_value_t){.t=CSS_V_KW,.kw=CSS_LIST_STRING,.p=css_dup(s->d->arena,t.s,t.n)};
            else{int k=css_keyword(&t,props[P(LIST_TYPE)].words);v[0]=(css_value_t){.t=CSS_V_KW,.kw=k<0?CSS_LIST_DECIMAL:k};}
        }
        if(!any)return 0;
        if(none_&&v[0].t==CSS_V_INITIAL)v[0]=(css_value_t){.t=CSS_V_KW,.kw=CSS_LIST_NONE};
        break;
    }
    case SH_RADIUS:return radius(s,l);
    case SH_BACKGROUND:return background(s,0);
    case SH_MASK:return background(s,1);
    case SH_BG_X:case SH_BG_Y:{ /* the other axis is lost: it is nearly always 0 or set too */
        css_cur_t c=s->c;css_len_t x,y;css_env_t e=none;if(!css_read_position(&c,&e,&x,&y))return 0;
        size_t n=(size_t)(s->c.end-s->c.p);char *t=web_arena_alloc(s->d->arena,n+8);if(!t)return 0;
        if(d->id==SH_BG_X){memcpy(t,s->c.p,n);memcpy(t+n," 0",2);}else{memcpy(t,"0 ",2);memcpy(t+2,s->c.p,n);}
        css_cur_t k={t,t+n+2};css_tok_t word=css_peek(s->c);if(word.t==CSS_T_IDENT)k=s->c;
        if(!parse_value(P(BG_POSITION),&k,s->d->arena,NULL,&v[0]))return 0;
        s->c.p=s->c.end;return put(s,P(BG_POSITION),v[0]);
    }
    case SH_FONT:return font(s);
    case SH_FONT_VARIANT:{css_value_t x=INITIAL;while(!css_end(s->c)){if(try(s,P(FONT_CAPS),&x))continue;css_tok_t t=css_next_solid(&s->c);if(t.t==CSS_T_FUNC)css_block(&s->c,')');else if(t.t!=CSS_T_IDENT)return 0;}return put(s,P(FONT_CAPS),x);}
    case SH_FLEX:return flex(s);
    case SH_GRID_ROW:case SH_GRID_COLUMN:case SH_GRID_AREA:return grid_place(s,l);
    case SH_GRID_TEMPLATE:return grid_template(s,0);
    case SH_GRID:return grid_template(s,1);
    case SH_CONTAINER:v[0]=v[1]=INITIAL;if(!value(s,l[0],&v[0]))return 0;if(css_delim(&s->c,'/')&&!value(s,l[1],&v[1]))return 0;break;
    default:return 0;
    }
    for(int i=0;l[i]>=0;i++)if(!put(s,l[i],v[i]))return 0;
    return 1;
}
static int wide_keyword(css_cur_t c){
    css_tok_t t=css_next_solid(&c);if(t.t!=CSS_T_IDENT||!css_end(c))return 0;
    return css_is(&t,"inherit")?CSS_V_INHERIT:css_is(&t,"initial")?CSS_V_INITIAL:css_is(&t,"unset")?CSS_V_UNSET:css_is(&t,"revert")||css_is(&t,"revert-layer")?CSS_V_REVERT:0;
}
char *css_quirk(const char *name,size_t n,const char *v,size_t len){
    static const char *const lengths[]={"border-spacing","border-top-width","border-right-width","border-bottom-width","border-left-width","border-width","bottom","clip","font-size","height","left","letter-spacing","margin-top","margin-right","margin-bottom","margin-left","margin","max-height","max-width","min-height","min-width","padding-top","padding-right","padding-bottom","padding-left","padding","right","text-indent","top","vertical-align","width","word-spacing",
        "background-color","border-color","border-top-color","border-right-color","border-bottom-color","border-left-color","color"};
    unsigned i=0;while(i<sizeof(lengths)/sizeof(*lengths)&&!css_word(name,n,lengths[i]))i++;
    if(i==sizeof(lengths)/sizeof(*lengths)||len>400)return NULL;
    int color=i>=32,changed=0;char *o=malloc(len*3+1),*q=o;if(!o)return NULL;
    for(css_cur_t c={v,v+len};;){
        css_tok_t t=css_next(&c);if(t.t==CSS_T_END)break;
        size_t k=(size_t)(c.p-t.s),hex=0;if(t.t==CSS_T_FUNC||t.t==CSS_T_STRING||t.t==CSS_T_URL||t.t==CSS_T_BAD){free(o);return NULL;}
        if(color){while(hex<k&&isxdigit((unsigned char)t.s[hex]))hex++;if(hex==k&&(k==3||k==6)){*q++='#';changed=1;}}
        memcpy(q,t.s,k);q+=k;if(!color&&t.t==CSS_T_NUM&&t.v!=0){*q++='p';*q++='x';changed=1;}
    }
    *q=0;if(changed)return o;
    free(o);return NULL;
}
int css_parse_declaration(css_decls_t *d,const char *name,size_t n,const char *text,size_t len,int important){
    while(len&&(text[len-1]==' '||text[len-1]=='\n'||text[len-1]=='\t'||text[len-1]=='\r'))len--;
    css_cur_t c={text,text+len};css_skip_ws(&c);
    if(n>2&&name[0]=='-'&&name[1]=='-'){
        css_var_t *v=WEB_NEW(d->arena,css_var_t);if(!v)return 0;
        int wide=wide_keyword(c);
        v->name=css_dup(d->arena,name,n);v->length=(uint32_t)strlen(v->name);v->hash=web_hash(v->name,v->length);
        v->value=wide==CSS_V_INITIAL?NULL:web_arena_strndup(d->arena,c.p,(size_t)(c.end-c.p));
        return emit(d,CSS_CUSTOM,(css_value_t){.t=(uint8_t)(wide>CSS_V_INITIAL||wide==CSS_V_INHERIT?CSS_V_INHERIT:CSS_V_PTR),.p=v},important,0);
    }
    int swap,alias;const shorthand_t *sh;int p=find(name,n,&swap,&sh,&alias);
    if(css_end(c))return 0;
    if(p<0){
        int k=css_kept_find(name,n),whole=k<0?0:wide_keyword(c);if(k<0)return 0;
        if(!whole&&!memmem(c.p,(size_t)(c.end-c.p),"var(",4)&&!css_kept_valid(k,c.p,(size_t)(c.end-c.p)))return 0;
        css_var_t *v=WEB_NEW(d->arena,css_var_t);if(!v)return 0;
        v->name=css_kept_name((unsigned)k,NULL);v->hash=(uint32_t)k;v->length=(uint32_t)(c.end-c.p);v->value=web_arena_strndup(d->arena,c.p,v->length);
        return emit(d,CSS_KEPT,(css_value_t){.t=CSS_V_PTR,.p=v},important,0);
    }
    if(alias>=0&&p>=0&&p<CSS_LONGHANDS){ /* the same property with other words */
        const char *s=c.p;size_t z=(size_t)(c.end-c.p);
        if(p==P(BREAK_BEFORE)||p==P(BREAK_AFTER)){const char *k=name;size_t q=n;css_canonical(&k,&q,&s,&z);}
        else if(p==P(WHITE_SPACE)){static const char *const to[]={"collapse","normal","preserve","pre-wrap","preserve-breaks","pre-line"};for(int i=0;i<6;i+=2)if(css_word(s,z,to[i])){s=to[i+1];z=strlen(s);break;}}
        c=(css_cur_t){s,s+z};
    }
    size_t before=d->count;int wide=wide_keyword(c);
    if(wide){
        css_value_t v={.t=(uint8_t)wide};
        if(p==SH_ALL){for(int i=0;i<CSS_LONGHANDS;i++)if(i!=P(DIRECTION)&&i!=P(UNICODE_BIDI)&&!emit(d,i,v,important,0))return 0;return 1;}
        const short *l=p<CSS_LONGHANDS?NULL:css_shorthand_list(p);
        if(!l)return emit(d,p,v,important,swap);
        for(;*l>=0;l++)if(!emit(d,*l,v,important,swap))return 0;
        return 1;
    }
    for(css_cur_t k=c;;){
        css_tok_t t=css_next(&k);if(t.t==CSS_T_END)break;
        if(t.t==CSS_T_BAD)return 0;
        if(t.t==CSS_T_FUNC&&(css_is(&t,"var")||css_is(&t,"env"))){
            css_value_t v={.t=CSS_V_VAR,.p=c.p,.len=(size_t)(c.end-c.p),.base=d->base,.kw=alias};
            return emit(d,p,v,important,swap);
        }
    }
    sh_t s={d,c,important,swap};int ok;
    if(p==SH_TRANSITION_PART||p==SH_ANIMATION_PART){
        /* Kept as text: the cascade joins the parts of one element. */
        css_value_t v={.t=CSS_V_TEXT,.p=c.p,.len=(size_t)(c.end-c.p),.kw=alias};return emit(d,p,v,important,0);
    }
    if(p<CSS_LONGHANDS){css_value_t v;ok=parse_value(p,&s.c,d->arena,d->base,&v)&&css_end(s.c)&&put(&s,p,v);}
    else ok=sh&&shorthand(&s,sh)&&css_end(s.c);
    if(!ok)d->count=before;
    char *fixed;if(!ok&&d->quirks&&(fixed=css_quirk(name,n,c.p,(size_t)(c.end-c.p)))){
        const char *kept=web_arena_strndup(d->arena,fixed,strlen(fixed));int q=d->quirks;free(fixed);if(!kept)return 0;
        d->quirks=0;ok=css_parse_declaration(d,name,n,kept,strlen(kept),important);d->quirks=q;
    }
    return ok;
}
/* `name` of a declaration whose value had var(); text is the value after substitution. */
int css_parse_pending(css_decls_t *d,const css_decl_t *from,const char *text,size_t len){
    int p=from->prop;const char *name=p<CSS_LONGHANDS?props[p].name:from->v.kw>=0?aliases[from->v.kw].name:NULL;
    for(unsigned j=0;!name&&j<ENTRIES_SHORT;j++)if(shorthands[j].id==p)name=shorthands[j].name;
    return name&&css_parse_declaration(d,name,strlen(name),text,len,from->important);
}
/* Joins transition-duration and the like into what the shorthands hold. */
void css_apply_anim_part(css_style_t *s,const css_decl_t *d,web_arena_t *a){
    int part=d->v.kw;const char *name=aliases[part].name;int animation=d->prop==SH_ANIMATION_PART;
    const css_anim_t *old=animation?s->animation:s->transition;css_cur_t c={d->v.p,(const char *)d->v.p+d->v.len};
    const char *suffix=name+(animation?10:11);css_anim_t *items[16];unsigned n=0;
    while(old&&n<16){css_anim_t *k=WEB_NEW(a,css_anim_t);if(!k)return;*k=*old;items[n++]=k;old=old->next;}
    unsigned given=0;
    do{
        css_skip_ws(&c);css_cur_t at=c;
        while(!css_end(c)){css_cur_t k=c;css_tok_t t=css_next_solid(&k);if(t.t==CSS_T_DELIM&&t.c==',')break;if(t.t==CSS_T_FUNC)css_block(&k,')');c=k;}
        css_cur_t item={at.p,c.p};if(given==16)break;
        int lead=!strcmp(suffix,"name")||!strcmp(suffix,"property");
        if(given>=n){
            /* The names decide how many there are; a part given first makes room. */
            css_anim_t *k=WEB_NEW(a,css_anim_t);if(!k)return;
            if(n&&!lead)*k=*items[given%n];
            else{k->prop=-1;k->count=1;k->timing=(css_timing_t){0,0.25,0.1,0.25,1};if(n){k->duration=items[given%n]->duration;k->delay=items[given%n]->delay;k->timing=items[given%n]->timing;}}
            items[n++]=k;
        }
        css_anim_t *k=items[given++];int kind;css_value_t v;css_tok_t t=css_peek(item);
        if(!strcmp(suffix,"duration")||!strcmp(suffix,"delay")){if(css_read_number(&item,NULL,&kind,&v)&&kind==3){if(suffix[1]=='u')k->duration=(float)v.n;else k->delay=(float)v.n;}}
        else if(!strcmp(suffix,"timing-function"))css_read_timing(&item,&k->timing);
        else if(!strcmp(suffix,"name"))k->name=css_is(&t,"none")?NULL:css_dup(a,t.s,t.n);
        else if(!strcmp(suffix,"property")){k->prop=css_is(&t,"all")?-1:css_is(&t,"none")?-2:css_find_property(t.s,t.n);if(k->prop<-1||(k->prop<0&&!css_is(&t,"all")))k->prop=-2;}
        else if(!strcmp(suffix,"iteration-count"))k->count=css_is(&t,"infinite")?-1:(float)t.v;
        else if(!strcmp(suffix,"direction")){int w=css_keyword(&t,"normal|reverse|alternate|alternate-reverse");if(w>=0)k->direction=(uint8_t)w;}
        else if(!strcmp(suffix,"fill-mode")){int w=css_keyword(&t,"none|forwards|backwards|both");if(w>=0)k->fill=(uint8_t)w;}
        else if(!strcmp(suffix,"play-state"))k->paused=(uint8_t)css_is(&t,"paused");
    }while(css_delim(&c,','));
    for(unsigned i=given;given&&i<n;i++){ /* repeat a short list */
        css_anim_t *k=items[i],*f=items[i%given];
        if(!strcmp(suffix,"duration"))k->duration=f->duration;
        else if(!strcmp(suffix,"delay"))k->delay=f->delay;
        else if(!strcmp(suffix,"timing-function"))k->timing=f->timing;
        else if(!strcmp(suffix,"name")||!strcmp(suffix,"property")){n=given;break;}
    }
    for(unsigned i=0;i<n;i++)items[i]->next=i+1<n?items[i+1]:NULL;
    if(animation)s->animation=n?items[0]:NULL;else s->transition=n?items[0]:NULL;
}
/* Reads `name: value;` and goes behind it. 0 with the cursor unmoved when a nested rule or junk is there. */
int css_read_declaration(css_cur_t *at,css_tok_t *name,css_cur_t *value,int *important){
    css_cur_t c=*at;*name=css_next_solid(&c);*important=0;
    if(name->t!=CSS_T_IDENT||!css_delim(&c,':'))return 0;
    int custom=name->n>2&&name->s[0]=='-'&&name->s[1]=='-';const char *start=c.p,*end,*bang=NULL;
    for(;;){
        css_tok_t t=css_next(&c);
        if(t.t==CSS_T_END){end=c.end;break;}
        if(t.t==CSS_T_FUNC)css_block(&c,')');
        else if(t.t==CSS_T_DELIM){
            if(t.c==';'){end=c.p-1;break;}
            if(t.c=='{'&&!custom)return 0;
            if(t.c=='('||t.c=='['||t.c=='{')css_block(&c,t.c=='('?')':t.c=='['?']':'}');
            else if(t.c=='!')bang=c.p-1;
        }
    }
    if(bang){css_cur_t w={bang+1,end};if(css_take(&w,"important")&&css_end(w)){*important=1;end=bang;}}
    *value=(css_cur_t){start,end};*at=c;return 1;
}
int css_parse_declarations(css_decls_t *d,const char *text,size_t n){
    css_cur_t c={text,text+n},value;css_tok_t name;int important;
    while(!css_end(c)){
        if(css_read_declaration(&c,&name,&value,&important)){css_parse_declaration(d,name.s,name.n,value.p,(size_t)(value.end-value.p),important);continue;}
        for(;;){ /* junk up to the next semicolon */
            css_tok_t t=css_next(&c);if(t.t==CSS_T_END||(t.t==CSS_T_DELIM&&t.c==';'))break;
            if(t.t==CSS_T_FUNC)css_block(&c,')');
            else if(t.t==CSS_T_DELIM&&(t.c=='('||t.c=='['||t.c=='{'))css_block(&c,t.c=='('?')':t.c=='['?']':'}');
        }
    }
    return !d->arena->failed;
}
int css_supports(const char *name,size_t n,const char *value,size_t len){
    web_arena_t a={0};css_decls_t d={.arena=&a};
    int ok=css_parse_declaration(&d,name,n,value,len,0);
    free(d.list);web_arena_free(&a);return ok;
}
/* ---- computed style ---- */
static const css_len_t automatic={.t=CSS_AUTO};
void css_style_initial(css_style_t *s){
    memset(s,0,sizeof(*s));
    s->color=0xff000000u;s->font_size=16;s->font_weight=400;s->line_height.t=CSS_NORMAL;s->tab_size=8;s->stroke_width.px=1;s->fill_opacity=s->stroke_opacity=s->stop_opacity=1;s->miter=4;s->stop_color=0xff000000u;s->underline_offset=automatic;
    for(int i=0;i<4;i++){s->inset[i]=automatic;s->border_width[i]=3;s->border_color[i]=CSS_CURRENT;}
    s->width=s->height=s->min_width=s->min_height=s->flex_basis=s->column_width=s->decoration_thickness=automatic;
    s->max_width.t=s->max_height.t=s->perspective.t=CSS_NONE;s->outline_width=s->column_rule_width=3;
    s->text_stroke=s->outline_color=s->column_rule_color=s->decoration_color=CSS_CURRENT;s->opacity=1;s->flex_shrink=1;
    s->row_gap.t=s->column_gap.t=CSS_NORMAL;s->ratio_auto=1;
    s->align_self=s->justify_self=CSS_A_AUTO;s->resize=0;
}
static void copy(css_style_t *s,const css_style_t *from,int p){
    const css_field_t *f=&fields[p];
    memcpy((char *)s+f->at,(const char *)from+f->at,f->size);
    if(f->size2)memcpy((char *)s+f->at2,(const char *)from+f->at2,f->size2);
}
void css_style_inherit(css_style_t *s,const css_style_t *parent){
    /* The inherited fields stand in front of `display`. */
    memcpy(s,parent,offsetof(css_style_t,display));
}
static float line_width(float w){return w>0&&w<1?1:floorf(w);}
void css_apply(css_style_t *s,int p,const css_value_t *v,const css_style_t *parent,const css_style_t *initial,const css_env_t *e){
    if(p<0||p>=CSS_LONGHANDS||!fields[p].size)return;
    const prop_t *d=&props[p];int t=v->t;
    if(t==CSS_V_UNSET||t==CSS_V_REVERT)t=d->inherited?CSS_V_INHERIT:CSS_V_INITIAL;
    if(t==CSS_V_INHERIT){copy(s,parent,p);return;}
    if(t==CSS_V_INITIAL||t==CSS_V_NONE){if(p==P(FONT_SIZE))s->font_fixed=s->font_mono=0;copy(s,initial,p);return;}
    void *at=(char *)s+fields[p].at;uint8_t *byte=at;css_len_t len={0};float *number=at;
    if(t==CSS_V_LEN)len=css_compute_len(v,e);
    else if(t==CSS_V_KW)len.t=(uint8_t)v->kw;
    switch(d->type){
    case CSS_TYPE_KW:*byte=(uint8_t)v->kw;if(p==P(LIST_TYPE))s->list_string=v->kw==CSS_LIST_STRING?v->p:NULL;return;
    case CSS_TYPE_DISPLAY:case CSS_TYPE_ALIGN:case CSS_TYPE_CURSOR:case CSS_TYPE_DECORATION:case CSS_TYPE_FLOW:case CSS_TYPE_WILL:case CSS_TYPE_CONTAIN:*byte=(uint8_t)v->kw;return;
    case CSS_TYPE_COLOR:case CSS_TYPE_COLOR_AUTO:{
        css_color_t c=v->color;int current;
        if(t==CSS_V_KW){*(p==P(CARET_COLOR)?&s->caret_set:&s->accent_set)=0;return;}
        if(t==CSS_V_TEXT){css_cur_t k={v->p,(const char *)v->p+v->len};if(!css_read_color(&k,e,&c,&current))return;}
        *(css_color_t *)at=c;if(p==P(TEXT_FILL))s->text_fill_set=1;else if(p==P(ACCENT))s->accent_set=1;else if(p==P(CARET_COLOR))s->caret_set=1;
        return;
    }
    case CSS_TYPE_LEN:case CSS_TYPE_LEN_AUTO:case CSS_TYPE_LEN_POS:case CSS_TYPE_SIZE:case CSS_TYPE_MAX_SIZE:case CSS_TYPE_GAP:case CSS_TYPE_SPACING:
        if(fields[p].size==sizeof(css_len_t))*(css_len_t *)at=len;else *number=css_len(&len,e->em);
        return;
    case CSS_TYPE_LINE_WIDTH:*number=line_width(css_len(&len,0));return;
    case CSS_TYPE_NUM:*number=t==CSS_V_LEN?-css_len(&len,0):(float)v->n;return; /* tab-size: a negative one is in px */
    case CSS_TYPE_INT:s->order=(int)v->n;return;
    case CSS_TYPE_INT_AUTO:
        if(p==P(Z_INDEX)){s->z_set=t!=CSS_V_KW;s->z_index=t==CSS_V_KW?0:(int)fmax(-2147483647.0,fmin(2147483647.0,v->n));}
        else *(int *)at=t==CSS_V_KW||v->n<1?0:(int)fmin(v->n,1000);
        return;
    case CSS_TYPE_ALPHA:*number=(float)(v->n<0?0:v->n>1?1:v->n);return;
    case CSS_TYPE_FONT_SIZE:{css_env_t k=*e;k.em=parent->font_size;k.line_height=css_line_height(parent);len=css_compute_len(v,&k);s->font_size=css_len(&len,parent->font_size);if(!(s->font_size>=0))s->font_size=0;if(s->font_size>2000)s->font_size=2000;if(v->unit==1){s->font_fixed=!v->kw;if(v->kw)s->font_mono=0;}else if(v->unit!=2&&v->unit!=20)s->font_fixed=1;return;}
    case CSS_TYPE_FAMILY:case CSS_TYPE_PAINT:case CSS_TYPE_IDENT:*(const void **)at=v->p;return;
    case CSS_TYPE_WEIGHT:{
        int w=parent->font_weight;
        if(t!=CSS_V_KW)w=(int)v->n;
        else if(v->kw==2)w=w<350?400:w<550?700:900;
        else w=w<550?100:w<750?400:700;
        s->font_weight=(short)w;return;
    }
    case CSS_TYPE_LINE_HEIGHT:
        if(t==CSS_V_NUM)len=(css_len_t){.pct=(float)(v->n*100)};
        else if(t==CSS_V_LEN)len=(css_len_t){.px=css_len(&len,e->em)};
        s->line_height=len;return;
    case CSS_TYPE_VALIGN:
        if(t==CSS_V_KW){s->vertical_align=(uint8_t)v->kw;s->vertical_offset=(css_len_t){0};}else{s->vertical_align=CSS_VA_LEN;s->vertical_offset=len;}
        return;
    case CSS_TYPE_RATIO:s->ratio=(float)v->n;s->ratio_auto=(uint8_t)v->kw;return;
    case CSS_TYPE_CLAMP:s->line_clamp=(int)v->n;return;
    case CSS_TYPE_CONTENT:if(t==CSS_V_KW){s->content=NULL;s->content_kind=(uint8_t)v->kw;return;}s->content_kind=2;break;
    case CSS_TYPE_ANY:return;
    default:break;
    }
    const void *out=v->p;
    if(t==CSS_V_TEXT){
        css_cur_t k={v->p,(const char *)v->p+v->len};
        const char *words=d->type==CSS_TYPE_CONTENT?props[P(LIST_TYPE)].words:d->words;
        if(!css_read_structure(d->type,words,&k,e,e->arena,v->base,&out))return;
    }
    const css_pos_list_t *pair=out;
    switch(d->type){
    case CSS_TYPE_RADIUS:{css_len_t *r=at;r[0]=pair->x;r[1]=pair->y;return;}
    case CSS_TYPE_PAIR:s->border_spacing_x=pair->x;s->border_spacing_y=pair->y;return;
    case CSS_TYPE_ORIGIN:s->origin_x=pair->x;s->origin_y=pair->y;s->origin_z=pair->z;s->origin_set=1;return;
    case CSS_TYPE_GRID_LINE:*(css_grid_line_t *)at=*(const css_grid_line_t *)out;return;
    default:*(const void **)at=out;return;
    }
}
float css_line_height(const css_style_t *s){ /* 0: normal, the font decides */
    return s->line_height.t==CSS_NORMAL?0:s->line_height.px+s->line_height.pct*s->font_size/100;
}
/* ---- text of a computed value ---- */
typedef struct {char *s;size_t n,cap;} out_t;
__attribute__((format(printf,2,3))) static void out(out_t *o,const char *f,...){
    va_list a;va_start(a,f);int n=vsnprintf(o->n<o->cap?o->s+o->n:NULL,o->n<o->cap?o->cap-o->n:0,f,a);va_end(a);if(n>0)o->n+=(size_t)n;
}
static void out_number(out_t *o,double v){
    if(fabs(v)<5e-7)v=0;
    char b[40];snprintf(b,sizeof(b),"%.6g",v);if(strchr(b,'e'))snprintf(b,sizeof(b),"%.0f",v);
    out(o,"%s",b);
}
static void out_px(out_t *o,double v){out_number(o,v);out(o,"px");}
static void out_color(out_t *o,css_color_t c){
    unsigned a=c>>24;
    if(a==255){out(o,"rgb(%u, %u, %u)",c>>16&255,c>>8&255,c&255);return;}
    double f=round(a/2.55)/100;if((unsigned)lround(f*255)!=a)f=round(a/0.255)/1000;
    out(o,"rgba(%u, %u, %u, ",c>>16&255,c>>8&255,c&255);out_number(o,f);out(o,")");
}
static void out_calc(out_t *o,const css_calc_t *n,int top){
    if(!n)return;
    switch(n->op){
    case 'n':out_number(o,n->v);return;
    case 'p':out_px(o,n->v);return;
    case '%':out_number(o,n->v);out(o,"%%");return;
    case '+':out(o,top?"calc(":"(");out_calc(o,n->a[0],0);out(o," + ");out_calc(o,n->a[1],0);out(o,")");return;
    case '*':out(o,top?"calc(":"(");out_calc(o,n->a[0],0);out(o," * ");out_number(o,n->v);out(o,")");return;
    default:out(o,n->op=='M'?"max(":"min(");out_calc(o,n->a[0],0);out(o,", ");out_calc(o,n->a[1],0);out(o,")");return;
    }
}
static void out_len(out_t *o,const css_len_t *l){
    static const char *const words[]={"","auto","none","normal","min-content","max-content","fit-content","content"};
    if(l->t==CSS_CALC)out_calc(o,l->calc,1);
    else if(l->t)out(o,"%s",words[l->t]);
    else if(l->pct!=0&&l->px!=0){out(o,"calc(");out_number(o,l->pct);out(o,"%% %c ",l->px<0?'-':'+');out_px(o,fabs(l->px));out(o,")");}
    else if(l->pct!=0){out_number(o,l->pct);out(o,"%%");}
    else out_px(o,l->px);
}
static int same_length(const css_len_t *a,const css_len_t *b){return a->t==b->t&&a->px==b->px&&a->pct==b->pct&&a->calc==b->calc;}
static void out_word(out_t *o,const char *words,int k){
    while(k-->0&&words)if((words=strchr(words,'|')))words++;
    if(words)out(o,"%.*s",(int)strcspn(words,"|"),words);
}
static void out_shadow(out_t *o,const css_shadow_t *w,int box){
    out_color(o,w->color);out(o," ");out_px(o,w->x);out(o," ");out_px(o,w->y);out(o," ");out_px(o,w->blur);
    if(box){out(o," ");out_px(o,w->spread);if(w->inset)out(o," inset");}
}
static void out_image(out_t *o,const css_image_t *i){
    static const char *const kinds[]={"none","","linear-gradient(","radial-gradient(","conic-gradient("};
    if(i->type==CSS_IMG_URL){out(o,"url(\"%s\")",i->url?i->url:"");return;}
    if(i->repeating)out(o,"repeating-");
    out(o,"%s",kinds[i->type]);if(!i->type)return;
    const char *sep="";
    if(i->type==CSS_IMG_LINEAR&&i->to_corner){out(o,"to %s%s",i->dy<0?"top ":"bottom ",i->dx<0?"left":"right");sep=", ";}
    else if(i->type!=CSS_IMG_RADIAL&&i->angle!=180&&!(i->type==CSS_IMG_CONIC&&i->angle==0)){out_number(o,i->angle);out(o,"deg");sep=", ";}
    for(unsigned k=0;k<i->stop_count;k++){
        out(o,"%s",sep);sep=", ";if(!i->stops[k].hint)out_color(o,i->stops[k].color);
        if(i->stops[k].has_pos){out(o,i->stops[k].hint?"":" ");out_len(o,&i->stops[k].pos);}
    }
    out(o,")");
}
static void out_breadth(out_t *o,const css_breadth_t *b){
    if(b->t==CSS_TRACK_LEN)out_len(o,&b->len);
    else if(b->t==CSS_TRACK_FR){out_number(o,b->fr);out(o,"fr");}
    else out(o,"%s",b->t==CSS_TRACK_AUTO?"auto":b->t==CSS_TRACK_MIN?"min-content":"max-content");
}
static void out_time(out_t *o,double v){out_number(o,v);out(o,"s");}
static void out_string(out_t *o,const char *s){out(o,"\"");for(;s&&*s;s++){if(*s=='"'||*s=='\\')out(o,"\\");out(o,"%c",*s);}out(o,"\"");}
static const struct {const char *name;double v[4];} timings[]={{"ease",{.25,.1,.25,1}},{"linear",{0,0,1,1}},{"ease-in",{.42,0,1,1}},{"ease-out",{0,0,.58,1}},{"ease-in-out",{.42,0,.58,1}}};
static int timing_named(const css_timing_t *t,int i){const double *v=timings[i].v;return !t->type&&fabs(t->a-v[0])<1e-6&&fabs(t->b-v[1])<1e-6&&fabs(t->c-v[2])<1e-6&&fabs(t->d-v[3])<1e-6;}
static int eases(const css_timing_t *t){return timing_named(t,0);}
static void out_timing(out_t *o,const css_timing_t *t){
    for(int i=0;i<5;i++)if(timing_named(t,i)){out(o,"%s",timings[i].name);return;}
    if(t->type){out(o,"steps(");out_number(o,t->a);out(o,t->b==1?", start)":t->b==2?", jump-none)":t->b==3?", jump-both)":")");return;}
    out(o,"cubic-bezier(");out_number(o,t->a);out(o,", ");out_number(o,t->b);out(o,", ");out_number(o,t->c);out(o,", ");out_number(o,t->d);out(o,")");
}
static void anim_piece(out_t *o,const css_anim_t *k,int what){ /* 0 name, 1 duration, 2 delay, 3 timing, 4 count, 5 direction, 6 fill, 7 state, 8 property */
    static const char *const directions[]={"normal","reverse","alternate","alternate-reverse"},*const fills[]={"none","forwards","backwards","both"};
    switch(what){
    case 0:out(o,"%s",k&&k->name?k->name:"none");break;
    case 1:out_time(o,k?k->duration:0);break;
    case 2:out_time(o,k?k->delay:0);break;
    case 3:if(k)out_timing(o,&k->timing);else out(o,"ease");break;
    case 4:if(k&&k->count<0)out(o,"infinite");else out_number(o,k?k->count:1);break;
    case 5:out(o,"%s",directions[k?k->direction&3:0]);break;
    case 6:out(o,"%s",fills[k?k->fill&3:0]);break;
    case 7:out(o,k&&k->paused?"paused":"running");break;
    default:out(o,"%s",!k||k->prop==-1?"all":k->prop<0?"none":css_property_name(k->prop)?css_property_name(k->prop):"all");
    }
}
int css_serialize_name(const css_style_t *s,const char *name,size_t n,char *buffer,size_t cap){
    int p=css_find_property(name,n);if(p<0)return -1;
    if(p!=SH_TRANSITION_PART&&p!=SH_ANIMATION_PART)return css_serialize(s,p,buffer,cap);
    out_t w={buffer,0,cap};if(cap)*buffer=0;
    const char *d=memchr(name,'-',n);if(!d)return -1;
    css_tok_t t={.t=CSS_T_IDENT,.s=d+1,.n=n-(size_t)(d+1-name)};const css_anim_t *k=p==SH_TRANSITION_PART?s->transition:s->animation;
    int what=css_keyword(&t,"name|duration|delay|timing-function|iteration-count|direction|fill-mode|play-state|property");if(what<0)return -1;
    if(!k)anim_piece(&w,NULL,what);
    for(;k;k=k->next){anim_piece(&w,k,what);if(k->next)out(&w,", ");}
    return (int)w.n;
}
int css_serialize(const css_style_t *s,int p,char *buffer,size_t cap){
    out_t w={buffer,0,cap},*o=&w;if(cap)*buffer=0;
    if(p>=CSS_LONGHANDS){ /* a shorthand: equal sides once, else the list */
        const short *l=css_shorthand_list(p);if(!l)return 0;
        char part[13][160];int n=0;for(;l[n]>=0&&n<13;n++)css_serialize(s,l[n],part[n],sizeof(part[n]));
        int edges=p==SH_MARGIN||p==SH_PADDING||p==SH_INSET||p==SH_BORDER_WIDTH||p==SH_BORDER_STYLE||p==SH_BORDER_COLOR||p==SH_RADIUS;
        if(p==SH_BORDER||p==SH_BORDER_BLOCK||p==SH_BORDER_INLINE)n=3;
        if(edges){if(!strcmp(part[3],part[1])){n=3;if(!strcmp(part[2],part[0])){n=2;if(!strcmp(part[1],part[0]))n=1;}}}
        else if((p==SH_OVERFLOW||p==SH_GAP)&&!strcmp(part[0],part[1]))n=1;
        else if(p==SH_FONT){
            for(int i=0;i<3;i++)if(strcmp(part[i],"normal")&&strcmp(part[i],"400"))out(o,"%s ",part[i]);
            out(o,"%s",part[3]);if(strcmp(part[4],"normal"))out(o," / %s",part[4]);
            out(o," %s",part[5]);return (int)o->n;
        }
        else if(p==SH_BACKGROUND){out(o,"%s %s %s %s %s / %s %s %s",part[0],part[1],part[4],part[5],part[2],part[3],part[6],part[7]);return (int)o->n;}
        else if(p==SH_LIST_STYLE){out(o,"%s %s %s",part[1],part[2],part[0]);return (int)o->n;}
        else if(p==SH_DECORATION){out(o,"%s",part[0]);if(strcmp(part[0],"none")){if(strcmp(part[1],"solid"))out(o," %s",part[1]);out(o," %s",part[2]);}return (int)o->n;}
        else if(p==SH_COLUMNS){if(!strcmp(part[0],"auto"))out(o,"%s",part[1]);else if(!strcmp(part[1],"auto"))out(o,"%s",part[0]);else out(o,"%s %s",part[0],part[1]);return (int)o->n;}
        else if(p==SH_BG_X||p==SH_BG_Y){char *k=strchr(part[0],' ');if(k&&!strchr(part[0],','))*k++=0;else k=part[0];out(o,"%s",p==SH_BG_X?part[0]:k);return (int)o->n;}
        else if(p==SH_GRID_ROW||p==SH_GRID_COLUMN||p==SH_GRID_AREA){while(n>1&&!strcmp(part[n-1],"auto"))n--;}
        else if(p==SH_PLACE_CONTENT||p==SH_PLACE_ITEMS||p==SH_PLACE_SELF){if(!strcmp(part[0],part[1]))n=1;}
        else if(p==SH_BORDER)for(int i=1;i<4;i++)for(int k=0;k<3;k++)if(strcmp(part[k],part[i*3+k]))return 0;
        for(int i=0;i<n;i++)out(o,"%s%s",i?(p==SH_GRID_ROW||p==SH_GRID_COLUMN||p==SH_GRID_AREA?" / ":" "):"",part[i]);
        return (int)o->n;
    }
    if(p<0)return 0;
    const prop_t *d=&props[p];const css_field_t *f=&fields[p];const void *at=(const char *)s+f->at;const void *ptr=f->size==sizeof(void *)?*(const void *const *)at:NULL;
    int byte=*(const uint8_t *)at;float number=f->size==4?*(const float *)at:0;
    if(!f->size){out(o,"%s",p==P(QUOTES)?"auto":"normal");return (int)o->n;}
    switch(d->type){
    case CSS_TYPE_KW:
        if(p==P(LIST_TYPE)&&s->list_type==CSS_LIST_STRING)out_string(o,s->list_string);
        else{if(p==P(TEXT_ALIGN)&&byte&CSS_TA_BLOCKS){out(o,"-webkit-");byte&=15;}out_word(o,d->words,byte);}
        break;
    case CSS_TYPE_DISPLAY:case CSS_TYPE_CURSOR:case CSS_TYPE_ALIGN:out_word(o,d->words,byte);break;
    case CSS_TYPE_DECORATION:if(!byte)out(o,"none");else{const char *sep="";for(int i=0;i<3;i++)if(byte&(1<<i)){out(o,"%s",sep);out_word(o,"underline|overline|line-through",i);sep=" ";}}break;
    case CSS_TYPE_FLOW:out(o,"%s%s",byte&1?"column":"row",byte&2?" dense":"");break;
    case CSS_TYPE_WILL:out(o,"%s",byte?"transform":"auto");break;
    case CSS_TYPE_CONTAIN:out(o,"%s",byte==0?"none":byte==3?"content":byte==1?"layout":"paint");break;
    case CSS_TYPE_COLOR:case CSS_TYPE_COLOR_AUTO:
        if(p==P(ACCENT)&&!s->accent_set){out(o,"auto");break;}
        if(p==P(CARET_COLOR)&&!s->caret_set){out_color(o,s->color);break;}
        {css_color_t c=*(const css_color_t *)at;if(c==CSS_CURRENT||(p==P(TEXT_FILL)&&!s->text_fill_set))c=s->color;out_color(o,c);}break;
    case CSS_TYPE_LINE_WIDTH:{
        int none_=p!=P(OUTLINE_WIDTH)&&p!=P(COLUMN_RULE_WIDTH)&&s->border_style[p-P(BORDER_TOP_WIDTH)]<2;
        out_px(o,none_?0:number);break;
    }
    case CSS_TYPE_SPACING:if(number==0){out(o,p==P(LETTER_SPACING)?"normal":"0px");break;}out_px(o,number);break;
    case CSS_TYPE_LEN:case CSS_TYPE_LEN_AUTO:case CSS_TYPE_LEN_POS:case CSS_TYPE_SIZE:case CSS_TYPE_MAX_SIZE:case CSS_TYPE_GAP:
        if(f->size==sizeof(css_len_t))out_len(o,at);else out_px(o,number);
        break;
    case CSS_TYPE_NUM:if(number<0)out_px(o,-number);else out_number(o,number);break;
    case CSS_TYPE_ALPHA:out_number(o,number);break;
    case CSS_TYPE_INT:out(o,"%d",s->order);break;
    case CSS_TYPE_INT_AUTO:if(p==P(Z_INDEX)?!s->z_set:!s->column_count)out(o,"auto");else out(o,"%d",p==P(Z_INDEX)?s->z_index:s->column_count);break;
    case CSS_TYPE_FONT_SIZE:out_px(o,s->font_size);break;
    case CSS_TYPE_WEIGHT:out(o,"%d",s->font_weight);break;
    case CSS_TYPE_LINE_HEIGHT:if(s->line_height.t==CSS_NORMAL)out(o,"normal");else out_px(o,css_line_height(s));break;
    case CSS_TYPE_FAMILY:{
        const char *c=s->font_family;if(!c){out(o,"\"Times New Roman\"");break;}
        while(*c){size_t n=strcspn(c,",");int quote=memchr(c,' ',n)!=NULL;out(o,quote?"\"%.*s\"":"%.*s",(int)n,c);c+=n;if(*c){c++;out(o,", ");}}
        break;
    }
    case CSS_TYPE_PAINT:
        if(p==P(SCROLLBAR_COLOR)){css_env_t e={.em=16,.rem=16,.current=s->color};char *k=ptr?css_tidy(ptr,strlen(ptr),CSS_TIDY_LOWER,&e):NULL;out(o,"%s",k?k:"auto");free(k);break;}
        out(o,"%s",ptr?(const char *)ptr:p==P(FILL)?"rgb(0, 0, 0)":"none");break;
    case CSS_TYPE_IDENT:out(o,"%s",ptr?(const char *)ptr:"none");break;
    case CSS_TYPE_VALIGN:if(s->vertical_align==CSS_VA_LEN)out_len(o,&s->vertical_offset);else out_word(o,"baseline|sub|super|top|text-top|middle|bottom|text-bottom",s->vertical_align);break;
    case CSS_TYPE_RATIO:if(s->ratio_auto)out(o,s->ratio>0?"auto ":"auto");if(s->ratio>0){out_number(o,s->ratio);out(o," / 1");}break;
    case CSS_TYPE_CLAMP:if(s->line_clamp)out(o,"%d",s->line_clamp);else out(o,"none");break;
    case CSS_TYPE_PAIR:out_len(o,&s->border_spacing_x);out(o," ");out_len(o,&s->border_spacing_y);break;
    case CSS_TYPE_RADIUS:{const css_len_t *r=at;out_len(o,&r[0]);if(r[0].px!=r[1].px||r[0].pct!=r[1].pct){out(o," ");out_len(o,&r[1]);}break;}
    case CSS_TYPE_ORIGIN:{css_len_t half={.pct=50};out_len(o,s->origin_set?&s->origin_x:&half);out(o," ");out_len(o,s->origin_set?&s->origin_y:&half);if(s->origin_set&&s->origin_z!=0){out(o," ");out_number(o,s->origin_z);out(o,"px");}break;}
    case CSS_TYPE_IMAGE:if(ptr)out_image(o,ptr);else out(o,"none");break;
    case CSS_TYPE_IMAGES:if(!ptr)out(o,"none");for(const css_image_list_t *i=ptr;i;i=i->next){out_image(o,&i->image);if(i->next)out(o,", ");}break;
    case CSS_TYPE_POSITIONS:
        if(!ptr)out(o,p==P(OBJECT_POSITION)||p==P(PERSPECTIVE_ORIGIN)?"50%% 50%%":"0%% 0%%");
        for(const css_pos_list_t *i=ptr;i;i=i->next){out_len(o,&i->x);out(o," ");out_len(o,&i->y);if(i->next)out(o,", ");}break;
    case CSS_TYPE_BG_SIZES:
        if(!ptr)out(o,"auto");
        for(const css_pos_list_t *i=ptr;i;i=i->next){if(i->kind==CSS_SIZE_LEN){out_len(o,&i->x);if(i->y.t!=CSS_AUTO){out(o," ");out_len(o,&i->y);}}else out_word(o,"auto|cover|contain",i->kind);if(i->next)out(o,", ");}break;
    case CSS_TYPE_REPEATS:
        if(!ptr)out(o,"repeat");
        for(const css_kw_list_t *i=ptr;i;i=i->next){
            static const char words[]="repeat|no-repeat|space|round";
            if(i->a==CSS_REPEAT&&i->b==CSS_NO_REPEAT)out(o,"repeat-x");else if(i->b==CSS_REPEAT&&i->a==CSS_NO_REPEAT)out(o,"repeat-y");
            else{out_word(o,words,i->a);if(i->a!=i->b){out(o," ");out_word(o,words,i->b);}}
            if(i->next)out(o,", ");
        }break;
    case CSS_TYPE_KWS:if(!ptr)out_word(o,d->words,0);for(const css_kw_list_t *i=ptr;i;i=i->next){out_word(o,d->words,i->a);if(i->next)out(o,", ");}break;
    case CSS_TYPE_SHADOW:if(!ptr)out(o,"none");for(const css_shadow_t *i=ptr;i;i=i->next){out_shadow(o,i,p==P(BOX_SHADOW));if(i->next)out(o,", ");}break;
    case CSS_TYPE_BORDER_IMAGE:{const css_border_image_t *b=ptr;if(!b){out(o,"none");break;}out_image(o,&b->image);for(int i=0;i<4;i++){out(o," ");out_number(o,b->slice[i]);if(b->slice_pct>>i&1)out(o,"%%");}if(b->fill)out(o," fill");break;}
    case CSS_TYPE_FILTER:
        if(!ptr)out(o,"none");
        for(const css_filter_t *i=ptr;i;i=i->next){
            out_word(o,"blur|brightness|contrast|grayscale|invert|opacity|saturate|sepia|hue-rotate|drop-shadow",i->fn);out(o,"(");
            if(i->fn==CSS_F_SHADOW)out_shadow(o,&i->shadow,0);else{out_number(o,i->v);out(o,i->fn==CSS_F_BLUR?"px":i->fn==CSS_F_HUE?"deg":"");}
            out(o,i->next?") ":")");
        }break;
    case CSS_TYPE_TRANSFORM:case CSS_TYPE_ROTATE:case CSS_TYPE_SCALE:{
        if(!ptr){out(o,"none");break;}
        const css_transform_t *f=ptr;double m[16];css_mat_one(m);css_transform_apply(m,f,0,0);
        if(d->type==CSS_TYPE_ROTATE){if(f->axis==3)for(int i=0;i<3;i++){out_number(o,f->v[i]);out(o," ");}else if(f->axis)out(o,f->axis==1?"x ":"y ");out_number(o,f->turn[0]);out(o,"deg");break;}
        if(d->type==CSS_TYPE_SCALE){out_number(o,m[0]);if(m[5]!=m[0]||m[10]!=1){out(o," ");out_number(o,m[5]);}if(m[10]!=1){out(o," ");out_number(o,m[10]);}break;}
        int flat=css_mat_flat(m),first=1;out(o,flat?"matrix(":"matrix3d(");for(int i=0;i<16;i++){if(flat&&(i%4>1||i/4==2))continue;if(!first)out(o,", ");first=0;out_number(o,m[i]);}out(o,")");break;
    }
    case CSS_TYPE_TRANSLATE:{const css_transform_t *i=ptr;if(!i){out(o,"none");break;}out_len(o,&i->x);if(i->y.px||i->y.pct||i->y.t||i->z!=0){out(o," ");out_len(o,&i->y);}if(i->z!=0){out(o," ");out_number(o,i->z);out(o,"px");}break;}
    case CSS_TYPE_TRACKS:{
        const css_tracks_t *g=ptr;if(!g){out(o,p==P(GRID_AUTO_ROWS)||p==P(GRID_AUTO_COLUMNS)?"auto":"none");break;}
        if(g->subgrid)out(o,"subgrid");
        for(unsigned i=0;i<g->count;i++){
            if(i)out(o," ");
            const css_track_t *k=&g->tracks[i];
            if(g->auto_repeat&&i==g->repeat_at)out(o,"repeat(%s, ",g->auto_repeat==1?"auto-fill":"auto-fit");
            if(k->max.t==CSS_TRACK_FIT){out(o,"fit-content(");out_len(o,&k->max.len);out(o,")");}
            else if(k->min.t==k->max.t&&k->min.len.px==k->max.len.px&&k->min.len.pct==k->max.len.pct)out_breadth(o,&k->max);
            else if(k->max.t==CSS_TRACK_FR&&k->min.t==CSS_TRACK_AUTO)out_breadth(o,&k->max);
            else{out(o,"minmax(");out_breadth(o,&k->min);out(o,", ");out_breadth(o,&k->max);out(o,")");}
            if(g->auto_repeat&&i+1==g->repeat_at+g->repeat_n)out(o,")");
        }break;
    }
    case CSS_TYPE_AREAS:{
        const css_areas_t *g=ptr;if(!g){out(o,"none");break;}
        for(unsigned r=0;r<g->rows;r++){out(o,"%s\"",r?" ":"");for(unsigned k=0;k<g->cols;k++)out(o,"%s%s",k?" ":"",g->cells[r*g->cols+k]?g->cells[r*g->cols+k]:".");out(o,"\"");}break;
    }
    case CSS_TYPE_GRID_LINE:{const css_grid_line_t *g=at;if(!g->line&&!g->span&&!g->name){out(o,"auto");break;}if(g->span)out(o,"span %d",g->span);else if(g->line)out(o,"%d",g->line);if(g->name)out(o,"%s%s",g->span||g->line?" ":"",g->name);break;}
    case CSS_TYPE_CONTENT:
        if(s->content_kind!=2){out(o,s->content_kind||s->pseudo?"none":"normal");break;}
        for(const css_content_t *i=s->content;i;i=i->next){if(i->type==CSS_CONTENT_STRING)out_string(o,i->text);else if(i->type==CSS_CONTENT_URL)out(o,"url(\"%s\")",i->text);else if(i->type==CSS_CONTENT_ATTR)out(o,"attr(%s)",i->text);else if(i->type==CSS_CONTENT_COUNTER)out(o,"counter(%s)",i->text);else out(o,i->type==CSS_CONTENT_OPEN_QUOTE?"open-quote":"close-quote");if(i->next)out(o," ");}break;
    case CSS_TYPE_COUNTER:if(!ptr)out(o,"none");for(const css_counter_t *i=ptr;i;i=i->next)out(o,"%s %d%s",i->name,i->value,i->next?" ":"");break;
    case CSS_TYPE_CLIP_PATH:{
        const css_clip_t *k=ptr;if(!k){out(o,"none");break;}
        static const char boxes[]="|margin-box|border-box|padding-box|content-box";
        if(k->text){if(k->type==6)out(o,"path(\"%s\")",k->text);else out(o,"%s",k->text);}
        if(!k->type||k->text){if(k->box)out_word(o,boxes,k->box);break;}
        if(k->type==1){out(o,"inset(");int n=!same_length(&k->v[3],&k->v[1])?4:!same_length(&k->v[2],&k->v[0])?3:!same_length(&k->v[1],&k->v[0])?2:1;for(int i=0;i<n;i++){if(i)out(o," ");out_len(o,&k->v[i]);}
            if(k->round){out(o," round");n=!same_length(&k->v[7],&k->v[5])?4:!same_length(&k->v[6],&k->v[4])?3:!same_length(&k->v[5],&k->v[4])?2:1;for(int i=0;i<n;i++){out(o," ");out_len(o,&k->v[4+i]);}}}
        else if(k->type==4){out(o,"polygon(");for(unsigned i=0;i<k->count;i++){if(i)out(o,", ");out_len(o,&k->points[i*2]);out(o," ");out_len(o,&k->points[i*2+1]);}}
        else{const char *gap="";out(o,k->type==2?"circle(":"ellipse(");for(int i=0;i<k->type-1;i++)if(k->v[i].t!=CSS_AUTO){out(o,"%s",gap);out_len(o,&k->v[i]);gap=" ";}if(k->at){out(o,"%sat ",gap);out_len(o,&k->v[2]);out(o," ");out_len(o,&k->v[3]);}}
        out(o,")");if(k->box){out(o," ");out_word(o,boxes,k->box);}break;
    }
    case CSS_TYPE_CLIP:{const css_clip_t *k=ptr;if(!k){out(o,"auto");break;}out(o,"rect(");for(int i=0;i<4;i++){if(i)out(o,", ");out_len(o,&k->v[i]);}out(o,")");break;}
    case CSS_TYPE_TRANSITION:{
        const css_anim_t *k=ptr;if(!k){out(o,"all");break;}
        for(;k;k=k->next){const char *of=k->prop==-1?NULL:k->prop<0?"none":css_property_name(k->prop);if(of)out(o,"%s ",of);out_time(o,k->duration);if(!eases(&k->timing)){out(o," ");out_timing(o,&k->timing);}if(k->delay!=0){out(o," ");out_time(o,k->delay);}if(k->next)out(o,", ");}break;
    }
    case CSS_TYPE_ANIMATION:{
        const css_anim_t *k=ptr;if(!k){out(o,"none");break;}
        for(;k;k=k->next){
            out_time(o,k->duration);if(!eases(&k->timing)){out(o," ");out_timing(o,&k->timing);}
            if(k->delay!=0){out(o," ");out_time(o,k->delay);}
            if(k->count!=1){out(o," ");anim_piece(o,k,4);}
            if(k->direction){out(o," ");anim_piece(o,k,5);}
            if(k->fill){out(o," ");anim_piece(o,k,6);}
            if(k->paused)out(o," paused");
            out(o," %s%s",k->name?k->name:"none",k->next?", ":"");
        }
        break;
    }
    default:break;
    }
    return (int)o->n;
}
