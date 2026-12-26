#ifndef VTSCREEN_H
#define VTSCREEN_H

#include <types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * A VT100 / ANSI terminal screen without the drawing (lib/libvtscreen/vtscreen.c): what a
 * program wrote to a pty, as a grid of cells. Used by the terminal window (term)
 * and the text consoles (consoled), which draw the cells themselves.
 *
 *   vtscreen_t vt;
 *   vt_init(&vt, 80, 25, 1000);           // 1000 lines of scrollback
 *   vt.reply = send_back; vt.ctx = ...;   // answers (cursor position report)
 *   vt_feed(&vt, buf, n);                 // bytes read from the pty master
 *   for each row y with vt_row_dirty(&vt, y): draw vt_cell(&vt, x, y)...
 *
 * The input is UTF-8: cells hold Unicode code points (U+FFFD for a bad byte).
 * Cursor moves, erase, colors (16, bold, 256 and RGB mapped to 16), insert and
 * delete of lines and characters, scroll region, save / restore of the cursor,
 * the alternate screen, cursor visibility, the cursor position report.
 * Lines scrolled off the top of the main screen go to the scrollback;
 * vt_scroll_view looks back (vt_cell then shows the old lines).
 */

typedef struct vt_cell {
    uint32_t ch;            // Unicode code point
    uint8_t fg, bg;         // palette indexes 0..15
    uint8_t attr;           // VT_BOLD...
    uint8_t reserved;
} vt_cell_t;

#define VT_BOLD         1
#define VT_REVERSE      2
#define VT_UNDERLINE    4
#define VT_WRAPPED      8       // last cell of a row: the line goes on in the next row

#define VT_DEF_FG       7
#define VT_DEF_BG       0
#define VT_MAX_PARAMS   16

typedef struct { int first, end; } vt_span_t;

// Selected text (vt_select_*). A place is a line and a gap between its cells:
// 0 before the first one. Lines are counted from the start of the output, so a
// selection stays on its text while that scrolls into the scrollback
typedef struct { int64_t line; int col; } vt_pos_t;

enum { VT_SELECT_NONE, VT_SELECT_CHARS, VT_SELECT_WORDS, VT_SELECT_LINES };

typedef struct vtscreen {
    int cols, rows;
    vt_cell_t *screen;          // rows * cols
    vt_cell_t *alt_saved;       // the main screen while the alternate one is shown
    int alt_cx, alt_cy;
    vt_cell_t *hist;            // hist_max * hist_cols, a ring
    int hist_cols, hist_max, hist_start, hist_len;
    int view;                   // lines scrolled back (0: the live screen)
    int64_t first_line;         // number of the screen's top line
    int sel_mode;               // VT_SELECT_*
    vt_pos_t sel_start, sel_end;    // the selection is between them
    vt_pos_t sel_from, sel_to;  // what the first click took (a word, a line)
    int cx, cy, wrap_pending;
    int saved_cx, saved_cy;
    uint8_t cur_fg, cur_bg, cur_attr;
    int top, bottom;            // scroll region, inclusive
    int cursor_on;
    vt_span_t *dirty;             // per row of the view
    int all_dirty;
    // Parser
    int state;
    int params[VT_MAX_PARAMS], nparams, private_mode;
    uint32_t utf8_cp;
    int utf8_left;
    // Answers to the program (cursor position report...), may be NULL
    void (*reply)(void *ctx, const char *s, int n);
    void *ctx;
} vtscreen_t;

int vt_init(vtscreen_t *vt, int cols, int rows, int history);  // 0, -1 without memory
void vt_free(vtscreen_t *vt);
int vt_resize(vtscreen_t *vt, int cols, int rows);  // keeps the bottom of the screen
void vt_reset(vtscreen_t *vt);
void vt_feed(vtscreen_t *vt, const void *buf, int n);

// The cell at (x, y) of the view: a scrollback line while scrolled back
vt_cell_t vt_cell(vtscreen_t *vt, int x, int y);
// 1 if the cursor shows at (x, y) of the view
int vt_is_cursor(vtscreen_t *vt, int x, int y);
// Rows to draw again: vt_row_dirty tells and clears (all of them after a change
// of the view, a resize, the alternate screen). Ask for every row, 0..rows-1
/* Consume a dirty [first,end) range. Visit rows in ascending order. */
int vt_take_span(vtscreen_t *vt, int y, vt_span_t *span);
void vt_mark_cursor(vtscreen_t *vt);
int vt_row_dirty(vtscreen_t *vt, int y);
int vt_any_dirty(vtscreen_t *vt);
void vt_mark_all(vtscreen_t *vt);
void vt_mark_row(vtscreen_t *vt, int y);

void vt_set_view(vtscreen_t *vt, int lines_back);  // 0: the live screen
void vt_scroll_view(vtscreen_t *vt, int delta);     // > 0 back in time

// Selection. start: a press at cell (x, y) of the view, right: in its right half;
// mode: by characters, words or lines. extend: the pointer moved there (x, y may
// be outside). It ends when the program changes the text under it
void vt_select_start(vtscreen_t *vt, int x, int y, int right, int mode);
void vt_select_extend(vtscreen_t *vt, int x, int y, int right);
void vt_select_all(vtscreen_t *vt);         // with the scrollback
void vt_select_clear(vtscreen_t *vt);
int vt_has_selection(const vtscreen_t *vt);
int vt_is_selected(const vtscreen_t *vt, int x, int y);     // the cell of the view
// The text, UTF-8, malloc'd and 0-terminated: wrapped rows joined, blanks at the
// end of a line left out, no line break at the end (a pasted command waits for
// Enter). NULL if nothing is selected
char *vt_selection_text(vtscreen_t *vt, size_t *length);

// UTF-8: decodes one code point at s (n bytes); *len gets its length (>= 1).
// U+FFFD for a bad sequence
uint32_t utf8_decode(const char *s, int n, int *len);
// Encodes c in out (at most 4 bytes), returns the length
int utf8_encode(uint32_t c, char *out);

#ifdef __cplusplus
}
#endif

#endif
