#include <gui_icon_resource.h>
#include <gui_theme.h>
#include <gui_text.h>
#include <gui_widget.h>
#include <input.h>
#include "gui_components_internal.h"

typedef struct {
    int64_t x, y;
    gui_rect_t clip;
} placement_t;

static placement_t place(placement_t parent, gui_rect_t r) {
    placement_t p = {parent.x + r.x, parent.y + r.y, {0}};
    gui_rect_t clip = parent.clip;
    int64_t x = p.x > clip.x ? p.x : clip.x;
    int64_t y = p.y > clip.y ? p.y : clip.y;
    int64_t right = p.x + r.w, bottom = p.y + r.h;
    if(right > (int64_t)clip.x + clip.w) right = (int64_t)clip.x + clip.w;
    if(bottom > (int64_t)clip.y + clip.h) bottom = (int64_t)clip.y + clip.h;
    if(right > x && bottom > y)
        p.clip = (gui_rect_t){x, y, right - x, bottom - y};
    return p;
}

static void layout_children(gui_widget_t *parent, int w, int h, int damage);

static int edge_at(gui_edge_t e, int size) {
    return (int)((int64_t)size * e.anchor / GUI_ANCHOR_MAX) + e.offset;
}

static gui_rect_t place_rect(const gui_place_t *p, int w, int h) {
    int left = edge_at(p->left, w), top = edge_at(p->top, h);
    int right = edge_at(p->right, w), bottom = edge_at(p->bottom, h);
    return (gui_rect_t){left, top, right > left ? right - left : 0,
                        bottom > top ? bottom - top : 0};
}

/* New bounds of one widget; its placed children follow a size change. */
static void move_widget(gui_widget_t *widget, gui_rect_t r, int damage) {
    gui_rect_t old = widget->bounds;
    if(old.x == r.x && old.y == r.y && old.w == r.w && old.h == r.h) return;
    if(damage) gui_widget_invalidate(widget);
    widget->bounds = r;
    if(damage) gui_widget_invalidate(widget);
    if(old.w != r.w || old.h != r.h) {
        gui_container_layout(widget);
        layout_children(widget, r.w, r.h, damage);
    }
}

static void layout_children(gui_widget_t *parent, int w, int h, int damage) {
    for(gui_widget_t *child = parent->children; child; child = child->next)
        if(child->placed) move_widget(child, place_rect(&child->place, w, h), damage);
}

/* Follows the canvas size. A new canvas is redrawn whole, so the moves
 * add no damage of their own. */
static void sync_layout(gui_widgets_t *tree) {
    int w = tree->window->canvas.width, h = tree->window->canvas.height;
    if(w == tree->width && h == tree->height) return;
    tree->width = w;
    tree->height = h;
    layout_children(&tree->root, w, h, 0);
    gui_redraw_all(tree->redraw);
}

void gui_widgets_layout(gui_widgets_t *tree) {
    sync_layout(tree);
    gui_redraw_all(tree->redraw);
}

/* Bounds of an attached widget from its placement and its parent's size. */
static void place_attached(gui_widget_t *widget, int damage) {
    gui_widget_t *parent = widget->parent;
    sync_layout(widget->tree);
    int w = parent->parent ? parent->bounds.w : widget->tree->width;
    int h = parent->parent ? parent->bounds.h : widget->tree->height;
    move_widget(widget, place_rect(&widget->place, w, h), damage);
}

static placement_t window_space(gui_widgets_t *tree) {
    sync_layout(tree);
    return (placement_t){0, 0, {0, 0, tree->window->canvas.width,
                                      tree->window->canvas.height}};
}

static placement_t widget_space(gui_widget_t *widget) {
    if(!widget->parent) return window_space(widget->tree);
    return place(widget_space(widget->parent), widget->bounds);
}

void gui_widgets_init(gui_widgets_t *tree, gui_window_t *win, gui_redraw_t *redraw) {
    *tree = (gui_widgets_t){.window = win, .redraw = redraw, .active = 1,
                            .width = win->canvas.width, .height = win->canvas.height};
    tree->root.tree = tree;
}

void gui_widget_init(gui_widget_t *widget, const gui_widget_ops_t *ops, gui_rect_t bounds) {
    *widget = (gui_widget_t){.ops = ops, .bounds = bounds};
}

void gui_widget_invalidate(gui_widget_t *widget) {
    if(widget && widget->tree)
        gui_redraw_add(widget->tree->redraw, widget->tree->window, widget_space(widget).clip);
}

int gui_widget_attach(gui_widget_t *parent, gui_widget_t *child) {
    if(!parent || !parent->tree || !child || child->tree || child->parent) return -1;
    /* Bound recursion for paint, hit testing and invalidation. */
    unsigned depth = 0;
    for(gui_widget_t *node = parent; node; node = node->parent)
        if(++depth >= 32) return -1;
    gui_widget_t **link = &parent->children;
    while(*link) link = &(*link)->next;
    *link = child;
    child->parent = parent;
    child->tree = parent->tree;
    if(child->placed) place_attached(child, 0);
    gui_container_layout(parent);
    gui_widget_invalidate(child);
    return 0;
}

static void detach_children(gui_widget_t *widget) {
    gui_widgets_t *tree = widget->tree;
    gui_theme_forget(widget);
    gui_event_forget(widget);
    gui_table_forget(widget);
    while(widget->children) {
        gui_widget_t *child = widget->children;
        widget->children = child->next;
        detach_children(child);
    }
    if(tree->hover == widget) tree->hover = NULL;
    if(tree->focus == widget) tree->focus = NULL;
    if(tree->capture == widget) tree->capture = NULL;
    if(tree->selection == widget) tree->selection = NULL;
    if(tree->drag_over == widget) tree->drag_over = NULL;
    if(tree->drag_source == widget) tree->drag_source = NULL;
    widget->parent = widget->next = NULL;
    widget->tree = NULL;
}

void gui_widget_detach(gui_widget_t *widget) {
    if(!widget || !widget->parent) return;
    gui_widget_cancel_menus(widget);
    gui_widget_invalidate(widget);
    gui_widget_t *parent = widget->parent;
    gui_widget_t **link = &parent->children;
    while(*link != widget) link = &(*link)->next;
    *link = widget->next;
    detach_children(widget);
    gui_container_layout(parent);
}

void gui_widget_set_bounds(gui_widget_t *widget, gui_rect_t bounds) {
    gui_rect_t old = widget->bounds;
    widget->placed = 0;
    if(old.x == bounds.x && old.y == bounds.y && old.w == bounds.w && old.h == bounds.h) return;
    gui_widget_invalidate(widget);
    widget->bounds = bounds;
    gui_widget_invalidate(widget);
    if(old.w != bounds.w || old.h != bounds.h) {
        gui_container_layout(widget);
        layout_children(widget, bounds.w, bounds.h, 1);
    }
}

void gui_widget_place(gui_widget_t *widget, gui_place_t place) {
    widget->place = place;
    widget->placed = 1;
    if(widget->parent) place_attached(widget, 1);
}

static void paint_children(gui_widget_t *parent, gui_renderer_t *renderer, placement_t space) {
    gui_widgets_t *tree = parent->tree;
    for(gui_widget_t *widget = parent->children; widget; widget = widget->next) {
        if(widget->hidden) continue;
        placement_t p = place(space, widget->bounds);
        if(p.clip.w <= 0 || p.clip.h <= 0) continue;
        if(widget->ops && widget->ops->paint) {
            unsigned state = 0;
            if(tree->hover == widget) state |= GUI_WIDGET_HOVERED;
            if(tree->active && tree->focus == widget) state |= GUI_WIDGET_FOCUSED;
            if(tree->capture == widget && tree->hover == widget) state |= GUI_WIDGET_PRESSED;
            renderer->clip = p.clip;
            widget->ops->paint(widget, renderer,
                (gui_rect_t){p.x, p.y, widget->bounds.w, widget->bounds.h}, state);
        }
        paint_children(widget, renderer, p);
    }
}

void gui_widgets_paint(gui_widgets_t *tree, gui_renderer_t *renderer) {
    if(!renderer->drawing) return;
    gui_rect_t clip = renderer->clip;
    placement_t space = window_space(tree);
    space.clip = gui_render_intersect(space.clip, clip);
    paint_children(&tree->root, renderer, space);
    renderer->clip = clip;
}

static gui_widget_t *hit(gui_widget_t *parent, placement_t space, int x, int y, int passive) {
    gui_widget_t *target = NULL;
    for(gui_widget_t *widget = parent->children; widget; widget = widget->next) {
        if(widget->hidden) continue;
        placement_t p = place(space, widget->bounds);
        gui_rect_t r = p.clip;
        if(x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) continue;
        gui_widget_t *child = hit(widget, p, x, y, passive);
        if(child) target = child;
        else if(widget->ops && widget->ops->event && (passive || !widget->ops->passive))
            target = widget;
    }
    return target;
}

static void set_target(gui_widget_t **slot, gui_widget_t *widget) {
    if(*slot == widget) return;
    if(*slot && !(*slot)->ops->ignores_state) gui_widget_invalidate(*slot);
    *slot = widget;
    if(widget && !widget->ops->ignores_state) gui_widget_invalidate(widget);
}

gui_rect_t gui_widget_window_bounds(gui_widget_t *widget) {
    placement_t p = widget_space(widget);
    return (gui_rect_t){p.x, p.y, widget->bounds.w, widget->bounds.h};
}

static gui_widget_t *next_in_tree(gui_widget_t *node) {
    if(node->children) return node->children;
    while(node->parent) {
        if(node->next) return node->next;
        node = node->parent;
    }
    return NULL;
}

static gui_widget_t *tab_target(gui_widgets_t *tree, int reverse) {
    gui_widget_t *previous = NULL;
    int after = tree->focus == NULL;
    for(gui_widget_t *w = tree->root.children; w; w = next_in_tree(w)) {
        if(w == tree->focus) {
            if(reverse) return previous;
            after = 1;
        } else if(w->ops && w->ops->focusable && gui_widget_shown(w) && widget_space(w).clip.w > 0) {
            if(!reverse && after) return w;
            previous = w;
        }
    }
    return reverse ? previous : NULL;
}

/* The hook of w or of its nearest ancestor that opens a menu. */
static int context_menu(gui_widgets_t *tree, gui_widget_t *w, int x, int y) {
    for(w = w ? w : &tree->root; w; w = w->parent)
        if(w->context_menu && w->context_menu(w, x, y)) return 1;
    return 0;
}

static int menu_key(const gui_event_t *event) {
    return event->value == 1 && (event->code == KC_COMPOSE ||
           (event->code == KC_F10 && (event->mods & INPUT_MOD_SHIFT)));
}

static gui_widget_t *widget_at(gui_widgets_t *tree, int x, int y) {
    gui_widget_t *target = hit(&tree->root, window_space(tree), x, y, 0);
    return target ? target : hit(&tree->root, window_space(tree), x, y, 1);
}

static void leave_drag(gui_widgets_t *tree, const gui_event_t *event) {
    gui_widget_t *old = tree->drag_over;
    gui_event_t left = {.type = GUI_DRAG_LEAVE, .win = event->win};
    tree->drag_over = NULL;
    if(old) old->drag(old, &left);
}

static int drag_event(gui_widgets_t *tree, const gui_event_t *event) {
    gui_widget_t *w;
    if(event->type == GUI_DRAG_LEAVE) {
        leave_drag(tree, event);
        return 0;
    }
    if(event->type == GUI_DRAG_END) {
        w = tree->drag_source;
        tree->drag_source = NULL;
        return w && w->drag && w->drag(w, event);
    }
    w = widget_at(tree, event->x, event->y);
    for(w = w ? w : &tree->root; w; w = w->parent) {
        if(!w->drag) continue;
        if(event->type == GUI_DRAG_OVER) {
            if(!w->drag(w, event)) continue;
            if(w != tree->drag_over) leave_drag(tree, event);
            tree->drag_over = w;
            return 1;
        }
        /* A drop goes to the widget that answered. */
        if(w != tree->drag_over) continue;
        tree->drag_over = NULL;
        return w->drag(w, event);
    }
    leave_drag(tree, event);
    return 0;
}

int gui_widgets_event(gui_widgets_t *tree, const gui_event_t *event) {
    if(event->win != tree->window->id) return 0;
    if(gui_menubar_route(tree, event)) return 1;
    if(event->type >= GUI_DRAG_OVER && event->type <= GUI_DRAG_END) return drag_event(tree, event);
    if(event->type == GUI_ENTER && !event->value) {
        set_target(&tree->hover, NULL);
        return 0;
    }
    if(event->type == GUI_FOCUS) {
        tree->active = !!event->value;
        if(tree->focus && !tree->focus->ops->ignores_state) gui_widget_invalidate(tree->focus);
        if(!tree->active) {
            set_target(&tree->capture, NULL);
            set_target(&tree->hover, NULL);
        }
        return 0;
    }
    gui_widget_t *target;
    if(event->type == GUI_KEY) {
        gui_widget_t *focus = tree->focus;
        int tab_to_widget = focus && focus->ops->wants_tab && !(event->mods & INPUT_MOD_CTRL);
        if(tree->active && event->code == KC_TAB && event->value == 1 && !tab_to_widget) {
            set_target(&tree->focus, tab_target(tree, event->mods & INPUT_MOD_SHIFT));
            return 1;
        }
        if(tree->active && menu_key(event)) {
            /* From the keyboard the menu opens at the focused widget. */
            int x = 8, y = 8;
            if(focus) {
                gui_rect_t r = gui_widget_window_bounds(focus);
                x = r.x + 8;
                y = r.y + (r.h < 24 ? r.h : 24);
            }
            if(context_menu(tree, focus, x, y)) return 1;
        }
        target = tree->active ? tree->focus : NULL;
    } else if(event->type == GUI_MOTION || event->type == GUI_BUTTON || event->type == GUI_WHEEL) {
        target = widget_at(tree, event->x, event->y);
        set_target(&tree->hover, target);
        if(event->type == GUI_BUTTON && event->code == BTN_RIGHT && event->value &&
           context_menu(tree, target, event->x, event->y)) {
            if(target && target->ops->focusable) set_target(&tree->focus, target);
            return 1;
        }
        if(event->type == GUI_BUTTON && event->code == BTN_LEFT) {
            if(event->value) {
                gui_widget_invalidate(tree->selection);
                tree->selection = NULL;
                set_target(&tree->focus, target && target->ops->focusable ? target : NULL);
                set_target(&tree->capture, target);
            } else if(tree->capture) {
                target = tree->capture;
                set_target(&tree->capture, NULL);
                if(target != tree->hover && !target->ops->drags) return 1;
            } else {
                return 0;
            }
        } else if(event->type == GUI_MOTION && tree->capture) {
            target = tree->capture;
        }
    } else {
        return 0;
    }
    if(gui_event_route(tree, target, event)) return 1;
    if(event->type == GUI_WHEEL) return gui_container_wheel(widget_at(tree, event->x, event->y), event);
    gui_widget_t *selection = event->type == GUI_KEY && tree->active ? tree->selection : NULL;
    return selection && selection != target && selection->ops->event(selection, event);
}

void gui_widget_focus(gui_widgets_t *tree, gui_widget_t *widget) {
    if(widget && (widget->tree != tree || !widget->ops || !widget->ops->focusable ||
                  !gui_widget_shown(widget))) return;
    set_target(&tree->focus, widget);
}

int gui_widget_shown(const gui_widget_t *widget) {
    if(!widget || !widget->tree) return 0;
    for(; widget; widget = widget->parent)
        if(widget->hidden) return 0;
    return 1;
}

static int inside(const gui_widget_t *node, const gui_widget_t *ancestor) {
    for(; node; node = node->parent)
        if(node == ancestor) return 1;
    return 0;
}

void gui_widget_set_hidden(gui_widget_t *widget, int hidden) {
    hidden = !!hidden;
    if(widget->hidden == hidden) return;
    if(hidden) {
        gui_widget_cancel_menus(widget);
        gui_widget_invalidate(widget);
    }
    widget->hidden = hidden;
    gui_widgets_t *tree = widget->tree;
    if(!tree) return;
    if(hidden) {
        if(inside(tree->hover, widget)) set_target(&tree->hover, NULL);
        if(inside(tree->focus, widget)) set_target(&tree->focus, NULL);
        if(inside(tree->capture, widget)) set_target(&tree->capture, NULL);
        if(inside(tree->selection, widget)) tree->selection = NULL;
        if(inside(tree->drag_over, widget)) tree->drag_over = NULL;
    } else {
        gui_widget_invalidate(widget);
    }
}

static uint32_t blend(uint32_t a, uint32_t b) {
    return ((a & 0xFEFEFE) >> 1) + ((b & 0xFEFEFE) >> 1);
}

void gui_control_skin_paint(gui_renderer_t *r,gui_rect_t b,const gui_control_skin_t *s,uint32_t bg,uint32_t border){
    int rad=s->radius,w=s->border_width;
    if(w<0)w=0;if(w>b.w/2)w=b.w/2;if(w>b.h/2)w=b.h/2;
    if(w){gui_render_rounded_fill(r,b,rad,border);b.x+=w;b.y+=w;b.w-=2*w;b.h-=2*w;rad=rad>w?rad-w:0;}
    if(b.w>0&&b.h>0)gui_render_rounded_fill(r,b,rad,bg);
}
static void button_paint(gui_widget_t *widget, gui_renderer_t *renderer, gui_rect_t r, unsigned state) {
    gui_button_t *button = (gui_button_t *)widget;
    if(button->disabled) state = 0;
    uint32_t bg = state & GUI_WIDGET_PRESSED ? blend(button->highlight, button->background) :
                  state & GUI_WIDGET_HOVERED ? blend(button->background, blend(button->background, button->highlight)) : button->background;
    uint32_t fg = button->disabled ? blend(button->foreground, button->background)
                                   : button->foreground;
    if(button->skin.enabled){bg=button->background;gui_control_skin_paint(renderer,r,&button->skin,bg,button->skin.border);}
    else if(button->variant == GUI_BUTTON_GHOST) {
        if(state & (GUI_WIDGET_PRESSED | GUI_WIDGET_HOVERED | GUI_WIDGET_FOCUSED))
            gui_render_rounded_box(renderer, r, 6, bg,
                state & GUI_WIDGET_FOCUSED ? button->highlight : bg);
    } else {
        uint32_t border = button->variant == GUI_BUTTON_LEGACY ? blend(bg, fg) : button->border;
        gui_render_rounded_box(renderer, r, 6, bg,
            state & GUI_WIDGET_FOCUSED ? button->highlight : border);
    }
    int has_text=button->label && *button->label;
    int size=r.h-8;
    if(size>20) size=20;
    if(size>r.w-8) size=r.w-8;
    int has_icon=button->icon_name && size>=8;
    int scale=button->skin.enabled?button->skin.text_scale:1;if(scale<1)scale=1;
    int room=button->skin.enabled?r.w-button->skin.pad_left-button->skin.pad_right:r.w-16;
    if(room<=0 || r.h<12) return;
    int icon_width=has_icon?size+(has_text?6:0):0;
    int text_width=has_text?gui_text_width(button->label,scale):0;
    if(text_width<0) text_width=0;
    if(text_width>room-icon_width) text_width=room-icon_width;
    if(text_width<0) text_width=0;
    int x=r.x+(r.w-icon_width-text_width)/2;
    if(has_icon) {
        gui_icon_draw_named(renderer,button->icon_name,(gui_rect_t){x,r.y+(r.h-size)/2,size,size},fg);
        x+=icon_width;
    }
    if(text_width>0)
        gui_render_text(renderer,x,r.y+(r.h-12*scale)/2,text_width,button->label,fg,scale);
}

static int button_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_button_t *button = (gui_button_t *)widget;
    if(button->disabled) return event->type != GUI_KEY;
    if(event->type == GUI_BUTTON && event->code == BTN_LEFT) {
        if(!event->value && button->activate) button->activate(button->data);
        return 1;
    }
    if(event->type == GUI_KEY && (event->ch == ' ' || event->code == KC_ENTER)) {
        if(event->value == 1 && button->activate) button->activate(button->data);
        return 1;
    }
    return 0;
}

void gui_button_init(gui_button_t *button, gui_rect_t bounds, const char *label,
                     uint32_t background, uint32_t foreground, uint32_t highlight,
                     void (*activate)(void *), void *data) {
    static const gui_widget_ops_t ops = {.paint = button_paint, .event = button_event, .focusable = 1};
    *button = (gui_button_t){.label = label, .background = background,
                            .foreground = foreground, .highlight = highlight,
                            .activate = activate, .data = data};
    gui_widget_init(&button->widget, &ops, bounds);
}

void gui_button_init_variant(gui_button_t *b, gui_rect_t bounds, const char *label,
                             int variant, void (*activate)(void *), void *data) {
    if(variant < GUI_BUTTON_PRIMARY || variant > GUI_BUTTON_DANGER)
        variant = GUI_BUTTON_SECONDARY;
    gui_button_init(b, bounds, label, 0, 0, 0, activate, data);
    b->variant = variant;
    gui_style_button(&b->widget, gui_theme_default());
}

void gui_button_set_disabled(gui_button_t *b, int disabled) {
    disabled = !!disabled;
    if(b->disabled == disabled) return;
    b->disabled = disabled;
    if(disabled && b->widget.tree) {
        gui_widgets_t *tree = b->widget.tree;
        if(tree->capture == &b->widget) tree->capture = NULL;
        if(tree->focus == &b->widget) gui_widget_focus(tree, NULL);
    }
    gui_widget_invalidate(&b->widget);
}

void gui_button_set_icon(gui_button_t *b,const char *name) {
    b->icon_name=name;
    gui_widget_invalidate(&b->widget);
}
