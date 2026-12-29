#include "gui_appearance.h"
/* Small modal dialogs: a message, a line of text, buttons (lib/libgui/include/gui_prompt.h) */
#include <gui_prompt.h>
#include <gui_controls.h>
#include <gui_menu.h>
#include <gui_redraw.h>
#include <gui_renderer.h>
#include <gui_text.h>
#include <gui_widget.h>
#include <input.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define PROMPT_W   440
#define PAD        14
#define LINE_H     20
#define FIELD_H    28
#define BUTTON_H   28
#define BUTTON_MIN 92
#define LABEL_LEN  32

#define C_BG       GUI_STYLE_BACKGROUND
#define C_PANEL    GUI_STYLE_PANEL
#define C_BUTTON   GUI_STYLE_SURFACE
#define C_ACCENT   GUI_STYLE_ACCENT
#define C_DANGER   0xC4504E
#define C_TEXT     GUI_STYLE_TEXT
#define C_LINE     GUI_STYLE_BORDER
#define C_WARN     0xF0B45A

static struct {
    gui_window_t *win;
    gui_redraw_t redraw;
    gui_renderer_t renderer;
    gui_widgets_t widgets;
    gui_label_t lines[GUI_PROMPT_LINES], error_label;
    gui_text_field_t field;
    gui_button_t buttons[3];        /* By GUI_PROMPT_*. */
    char labels[3][LABEL_LEN];
    char message[1024], text[GUI_TEXT_FIELD_MAX + 1], error[160];
    int line_count, has_field;
    gui_prompt_done_t done;
    void *data;
    int finish;
} prompt;

/* Splits the message into the lines of the labels. */
static void split_message(const char *message) {
    snprintf(prompt.message, sizeof(prompt.message), "%s", message ? message : "");
    char *s = prompt.message;
    for(int i = 0; i < GUI_PROMPT_LINES; i++) {
        prompt.lines[i].text = s;
        size_t n = strcspn(s, "\n");
        s += n;
        if(*s) *s++ = 0;
    }
}

static int count_lines(const char *message) {
    int n = 0;
    if(message && *message)
        for(n = 1; (message = strchr(message, '\n')) != NULL; message++) n++;
    return n < GUI_PROMPT_LINES ? n : GUI_PROMPT_LINES;
}

static void set_error(const char *error) {
    snprintf(prompt.error, sizeof(prompt.error), "%s", error);
    gui_widget_invalidate(&prompt.error_label.widget);
}

static void answer(int button) {
    const char *error = prompt.done
        ? prompt.done(button, prompt.has_field ? prompt.text : NULL, prompt.data) : NULL;
    if(error && button != GUI_PROMPT_CANCEL) set_error(error);
    else prompt.finish = 1;
}

static void button_action(void *data) {
    answer((int)((gui_button_t *)data - prompt.buttons));
}

static void field_enter(void *data) {
    (void)data;
    answer(GUI_PROMPT_ACCEPT);
}

static void field_changed(void *data) {
    (void)data;
    if(prompt.error[0]) set_error("");
}

static void paint(gui_window_t *win, gui_renderer_t *r) {
    int w = win->canvas.width, h = win->canvas.height, bar = BUTTON_H + 2 * PAD - 8;
    gui_render_fill(r, (gui_rect_t){0, 0, w, h}, C_BG);
    gui_render_fill(r, (gui_rect_t){0, h - bar, w, bar}, C_PANEL);
    gui_render_fill(r, (gui_rect_t){0, h - bar, w, 1}, C_LINE);
    gui_widgets_paint(&prompt.widgets, r);
}

static void repaint(void) {
    if(prompt.win) gui_redraw_render(&prompt.redraw, prompt.win, &prompt.renderer, paint);
}

static void attach(gui_widget_t *w, gui_place_t place) {
    gui_widget_attach(&prompt.widgets.root, w);
    gui_widget_place(w, place);
}

static void add_button(int id, const char *label, uint32_t color, uint32_t highlight) {
    gui_button_t *b = &prompt.buttons[id];
    snprintf(prompt.labels[id], LABEL_LEN, "%s", label);
    gui_button_init(b, (gui_rect_t){0}, prompt.labels[id], color, C_TEXT, highlight, button_action, b);
    gui_widget_attach(&prompt.widgets.root, &b->widget);
}

/* In one row at the right, Cancel last. */
static void place_buttons(void) {
    static const int order[] = {GUI_PROMPT_CANCEL, GUI_PROMPT_OTHER, GUI_PROMPT_ACCEPT};
    int right = PAD;
    for(int i = 0; i < 3; i++) {
        gui_button_t *b = &prompt.buttons[order[i]];
        if(!b->widget.tree) continue;
        int w = gui_text_width(b->label, 1) + 28;
        if(w < BUTTON_MIN) w = BUTTON_MIN;
        gui_widget_place(&b->widget, (gui_place_t){GUI_END(-right - w), GUI_END(-PAD + 4 - BUTTON_H),
                                                   GUI_END(-right), GUI_END(-PAD + 4)});
        right += w + 8;
    }
}

int gui_prompt_open(gui_window_t *parent, const gui_prompt_t *p, gui_prompt_done_t done, void *data) {
    if(!parent || !p) {
        errno = EINVAL;
        return -1;
    }
    if(prompt.win) {
        errno = EBUSY;
        return -1;
    }
    memset(&prompt, 0, sizeof(prompt));
    prompt.done = done;
    prompt.data = data;
    prompt.has_field = p->text != NULL;
    prompt.line_count = count_lines(p->message);

    int lines_h = prompt.line_count * LINE_H;
    int height = PAD + lines_h + (prompt.has_field ? FIELD_H + 6 : 0) +
                 (p->accept ? LINE_H : 0) + 6 + BUTTON_H + 2 * PAD - 8;
    prompt.win = gui_create_dialog(parent, p->title ? p->title : "", PROMPT_W, height, GUI_FLAG_NORESIZE);
    if(!prompt.win) return -1;
    gui_renderer_init_software(&prompt.renderer, &prompt.win->canvas);
    gui_widgets_init(&prompt.widgets, prompt.win, &prompt.redraw);

    for(int i = 0; i < prompt.line_count; i++) {
        gui_label_init(&prompt.lines[i], (gui_rect_t){0}, "", C_TEXT);
        attach(&prompt.lines[i].widget, (gui_place_t){
            GUI_START(PAD), GUI_START(PAD + i * LINE_H),
            GUI_END(-PAD), GUI_START(PAD + i * LINE_H + 16)});
    }
    split_message(p->message);
    int y = PAD + lines_h;
    if(prompt.has_field) {
        snprintf(prompt.text, sizeof(prompt.text), "%s", p->text);
        gui_text_field_init(&prompt.field, (gui_rect_t){0}, prompt.text, sizeof(prompt.text), 0);
        prompt.field.activate = field_enter;
        prompt.field.changed = field_changed;
        prompt.field.anchor = 0;
        if(p->select > 0 && (size_t)p->select < prompt.field.length)
            prompt.field.cursor = (size_t)p->select;
        attach(&prompt.field.widget, (gui_place_t){GUI_START(PAD), GUI_START(y),
                                                   GUI_END(-PAD), GUI_START(y + FIELD_H)});
        y += FIELD_H + 6;
    }
    gui_label_init(&prompt.error_label, (gui_rect_t){0}, prompt.error, C_WARN);
    if(p->accept)
        attach(&prompt.error_label.widget, (gui_place_t){GUI_START(PAD), GUI_START(y),
                                                         GUI_END(-PAD), GUI_START(y + 16)});

    /* In the order of Tab. */
    if(p->accept) add_button(GUI_PROMPT_ACCEPT, p->accept, p->danger ? C_DANGER : C_ACCENT, C_TEXT);
    if(p->other) add_button(GUI_PROMPT_OTHER, p->other, C_BUTTON, C_ACCENT);
    add_button(GUI_PROMPT_CANCEL, p->accept ? "Cancel" : "Close", C_BUTTON, C_ACCENT);
    place_buttons();
    gui_widget_focus(&prompt.widgets, prompt.has_field ? &prompt.field.widget :
                     &prompt.buttons[p->accept ? GUI_PROMPT_ACCEPT : GUI_PROMPT_CANCEL].widget);
    gui_redraw_all(&prompt.redraw);
    repaint();
    return 0;
}

int gui_prompt_is_open(void) {
    return prompt.win != NULL;
}

void gui_prompt_set_message(const char *message) {
    if(!prompt.win) return;
    split_message(message);
    gui_redraw_all(&prompt.redraw);
    repaint();
}

void gui_prompt_close(void) {
    if(!prompt.win) return;
    /* While the prompt is up only the menu of its text can be open. */
    if(gui_menu_is_open()) gui_menu_close();
    while(prompt.widgets.root.children) gui_widget_detach(prompt.widgets.root.children);
    gui_renderer_destroy(&prompt.renderer);
    gui_destroy(prompt.win);
    memset(&prompt, 0, sizeof(prompt));
}

static void settle(void) {
    if(prompt.finish) gui_prompt_close();
    else repaint();
}

int gui_prompt_event(const gui_event_t *ev) {
    if(!prompt.win) return 0;
    if(gui_menu_event(ev)) {
        settle();
        return 1;
    }
    if(ev->type == GUI_NONE) {
        /* An item of the field's menu ran inside gui_event. */
        settle();
        return 0;
    }
    if(ev->win != prompt.win->id) return 0;
    switch(ev->type) {
    case GUI_CLOSE:
        answer(GUI_PROMPT_CANCEL);
        break;
    case GUI_RESIZE:
        if(gui_resize(prompt.win, ev->w, ev->h) == 0) gui_widgets_layout(&prompt.widgets);
        break;
    default:
        if(gui_widgets_event(&prompt.widgets, ev) || ev->type != GUI_KEY || ev->value != 1) break;
        if(ev->code == KC_ESC)
            answer(GUI_PROMPT_CANCEL);
        else if(ev->code == KC_ENTER || ev->code == KC_KPENTER)
            answer(prompt.buttons[GUI_PROMPT_ACCEPT].widget.tree ? GUI_PROMPT_ACCEPT : GUI_PROMPT_CANCEL);
        break;
    }
    settle();
    return 1;
}
