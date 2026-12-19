#include <gui_icons.h>
#include <gui_text.h>
#include <input.h>
#include <stdlib.h>
#include <unistd.h>
#include <myos.h>

#define PICTURE 32
#define DRAG_START 4         /* Pixels the pointer moves before a press drags. */
#define DOUBLE_CLICK_MS 400
#define LEFT_HELD 1          /* GUI_MOTION code = held buttons, bit 0 = left. */

static void icon_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                       gui_rect_t r, unsigned state) {
    (void)state;
    gui_icon_t *icon = (gui_icon_t *)widget;
    if(icon->selected)
        gui_render_fill(renderer, (gui_rect_t){r.x + 2, r.y + 2, r.w - 4, r.h - 4},
                        icon->selection);
    int x = r.x + (r.w - PICTURE) / 2, y = r.y + 9;
    if(icon->image && icon->image_width && icon->image_height) {
        gui_render_image(renderer, (gui_rect_t){x, y, PICTURE, PICTURE}, icon->image,
                         icon->image_width,
                         (gui_rect_t){0, 0, icon->image_width, icon->image_height});
    } else if(icon->kind == GUI_ICON_FOLDER) {
        gui_render_fill(renderer, (gui_rect_t){x, y, 14, 9}, 0xEAC275);
        gui_render_fill(renderer, (gui_rect_t){x, y + 6, 32, 24}, 0xDFA94F);
    } else if(icon->kind == GUI_ICON_SHORTCUT) {
        gui_render_fill(renderer, (gui_rect_t){x + 4, y, 24, 32}, 0x73A9F4);
        gui_render_fill(renderer, (gui_rect_t){x, y + 20, 14, 12}, 0x20395C);
        gui_render_text(renderer, x + 3, y + 20, 10, ">", 0xFFFFFF, 1);
    } else {
        gui_render_fill(renderer, (gui_rect_t){x + 4, y, 24, 32}, 0xD4DFEF);
        gui_render_fill(renderer, (gui_rect_t){x + 9, y + 10, 14, 2}, 0x7086A7);
        gui_render_fill(renderer, (gui_rect_t){x + 9, y + 16, 14, 2}, 0x7086A7);
    }
    if(!icon->label || !*icon->label || r.w <= 16) return;
    /* A pill as wide as the label, centered; long labels end in "...". */
    int width = gui_text_width(icon->label, 1), room = r.w - 16;
    if(width > room || width <= 0) width = room;
    gui_rect_t pill = {r.x + (r.w - width - 12) / 2, r.y + PICTURE + 15, width + 12, 17};
    gui_render_fill(renderer, pill, icon->label_background);
    gui_render_text(renderer, pill.x + 6, pill.y + 2, width, icon->label, icon->foreground, 1);
}

void gui_icon_init(gui_icon_t *icon, const char *label, int kind, void *data) {
    static const gui_widget_ops_t ops = {.paint = icon_paint, .ignores_state = 1};
    *icon = (gui_icon_t){.label = label, .kind = kind, .column = -1, .row = -1,
                        .foreground = 0xF0F4FA, .label_background = 0x1A2433,
                        .selection = 0x315788, .data = data};
    gui_widget_init(&icon->widget, &ops, (gui_rect_t){0});
}

int gui_icon_grid_columns(const gui_icon_grid_t *grid) {
    int room = grid->widget.bounds.w - 2 * grid->margin;
    return room > 0 && grid->cell_width > 0 ? room / grid->cell_width : 0;
}

int gui_icon_grid_rows(const gui_icon_grid_t *grid) {
    int room = grid->widget.bounds.h - 2 * grid->margin;
    return room > 0 && grid->cell_height > 0 ? room / grid->cell_height : 0;
}

gui_rect_t gui_icon_grid_cell(const gui_icon_grid_t *grid, int column, int row) {
    return (gui_rect_t){grid->margin + column * grid->cell_width,
                        grid->margin + row * grid->cell_height,
                        grid->cell_width, grid->cell_height};
}

static void damage_cell(gui_icon_grid_t *grid, int column, int row) {
    gui_widgets_t *tree = grid->widget.tree;
    if(!tree) return;
    gui_rect_t origin = gui_widget_window_bounds(&grid->widget);
    gui_rect_t r = gui_icon_grid_cell(grid, column, row);
    r.x += origin.x;
    r.y += origin.y;
    gui_redraw_add(tree->redraw, tree->window, r);
}

static void select_icon(gui_icon_grid_t *grid, gui_icon_t *icon) {
    if(grid->selected == icon) return;
    if(grid->selected) {
        grid->selected->selected = 0;
        gui_widget_invalidate(&grid->selected->widget);
    }
    grid->selected = icon;
    if(icon) {
        icon->selected = 1;
        gui_widget_invalidate(&icon->widget);
    }
}

static void place(gui_icon_grid_t *grid, gui_icon_t *icon, int column, int row) {
    icon->column = column;
    icon->row = row;
    icon->selected = 0;
    icon->widget.bounds = gui_icon_grid_cell(grid, column, row);
    gui_widget_attach(&grid->widget, &icon->widget);
}

size_t gui_icon_grid_set(gui_icon_grid_t *grid, gui_icon_t *icons, size_t count) {
    gui_widget_t *self = &grid->widget;
    while(self->children) gui_widget_detach(self->children);
    grid->selected = grid->drag = grid->last_click = NULL;
    grid->dragging = 0;
    gui_widget_invalidate(self);

    int columns = gui_icon_grid_columns(grid), rows = gui_icon_grid_rows(grid);
    size_t cells = (size_t)columns * rows, placed = 0, next = 0;
    if(!self->tree || !cells) return 0;
    unsigned char *used = calloc(cells, 1);
    if(!used) return 0;
    /* Icons keep their cells first, so a new icon never takes a remembered one. */
    for(size_t i = 0; i < count; i++) {
        gui_icon_t *icon = &icons[i];
        if(icon->column < 0 || icon->row < 0 || icon->column >= columns ||
           icon->row >= rows || used[(size_t)icon->column * rows + icon->row])
            continue;
        used[(size_t)icon->column * rows + icon->row] = 1;
        place(grid, icon, icon->column, icon->row);
        placed++;
    }
    for(size_t i = 0; i < count && next < cells; i++) {
        gui_icon_t *icon = &icons[i];
        if(icon->widget.tree) continue;
        while(next < cells && used[next]) next++;
        if(next == cells) break;
        used[next] = 1;
        place(grid, icon, next / rows, next % rows);
        placed++;
    }
    free(used);
    return placed;
}

static gui_icon_t *icon_at(gui_icon_grid_t *grid, int x, int y) {
    gui_icon_t *found = NULL;
    for(gui_widget_t *child = grid->widget.children; child; child = child->next) {
        gui_rect_t r = gui_widget_window_bounds(child);
        if(x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h)
            found = (gui_icon_t *)child; /* Later icons are on top. */
    }
    return found;
}

static int cell_taken(gui_icon_grid_t *grid, gui_icon_t *except, int column, int row) {
    for(gui_widget_t *child = grid->widget.children; child; child = child->next) {
        gui_icon_t *icon = (gui_icon_t *)child;
        if(icon != except && icon->column == column && icon->row == row) return 1;
    }
    return 0;
}

static int clamp(int value, int limit) {
    return value < 0 ? 0 : value >= limit ? limit - 1 : value;
}

/* The cell under the dragged icon's center, or the free cell nearest to it. */
static void drop_target(gui_icon_grid_t *grid, gui_icon_t *icon, int *column, int *row) {
    int columns = gui_icon_grid_columns(grid), rows = gui_icon_grid_rows(grid);
    *column = icon->column;
    *row = icon->row;
    if(!columns || !rows) return;
    gui_rect_t b = icon->widget.bounds;
    int64_t cx = (int64_t)b.x + b.w / 2 - grid->margin;
    int64_t cy = (int64_t)b.y + b.h / 2 - grid->margin;
    int c = clamp(cx < 0 ? -1 : (int)(cx / grid->cell_width), columns);
    int r = clamp(cy < 0 ? -1 : (int)(cy / grid->cell_height), rows);
    if(!cell_taken(grid, icon, c, r)) {
        *column = c;
        *row = r;
        return;
    }
    int64_t best = INT64_MAX;
    for(int i = 0; i < columns; i++) {
        for(int j = 0; j < rows; j++) {
            int64_t dx = (int64_t)i * grid->cell_width + grid->cell_width / 2 - cx;
            int64_t dy = (int64_t)j * grid->cell_height + grid->cell_height / 2 - cy;
            int64_t distance = dx * dx + dy * dy;
            if(distance < best && !cell_taken(grid, icon, i, j)) {
                best = distance;
                *column = i;
                *row = j;
            }
        }
    }
}

static void press(gui_icon_grid_t *grid, int x, int y) {
    gui_icon_t *icon = icon_at(grid, x, y);
    select_icon(grid, icon);
    if(grid->select) grid->select(icon, grid->data);
    unsigned long now = ticks();
    if(icon && icon == grid->last_click && now - grid->click_time <= DOUBLE_CLICK_MS) {
        grid->last_click = grid->drag = NULL;
        if(grid->activate) grid->activate(icon, grid->data);
        return;
    }
    grid->last_click = icon;
    grid->click_time = now;
    grid->drag = icon;
    grid->dragging = 0;
    if(icon) {
        gui_rect_t b = gui_widget_window_bounds(&icon->widget);
        grid->press_x = x;
        grid->press_y = y;
        grid->grab_x = x - b.x;
        grid->grab_y = y - b.y;
    }
}

static void drag_to(gui_icon_grid_t *grid, int x, int y) {
    gui_icon_t *icon = grid->drag;
    if(!grid->dragging) {
        int64_t dx = (int64_t)x - grid->press_x, dy = (int64_t)y - grid->press_y;
        if(dx * dx + dy * dy < DRAG_START * DRAG_START) return;
        grid->dragging = 1;
        grid->last_click = NULL;
        grid->drop_column = icon->column;
        grid->drop_row = icon->row;
        /* Reattach as the last child so the icon paints above the others. */
        gui_widget_detach(&icon->widget);
        gui_widget_attach(&grid->widget, &icon->widget);
        damage_cell(grid, grid->drop_column, grid->drop_row);
    }
    gui_rect_t origin = gui_widget_window_bounds(&grid->widget);
    gui_rect_t b = icon->widget.bounds;
    b.x = x - grid->grab_x - origin.x;
    b.y = y - grid->grab_y - origin.y;
    gui_widget_set_bounds(&icon->widget, b);
    int column, row;
    drop_target(grid, icon, &column, &row);
    if(column != grid->drop_column || row != grid->drop_row) {
        damage_cell(grid, grid->drop_column, grid->drop_row);
        grid->drop_column = column;
        grid->drop_row = row;
        damage_cell(grid, column, row);
    }
}

static void release(gui_icon_grid_t *grid) {
    gui_icon_t *icon = grid->drag;
    grid->drag = NULL;
    if(!icon || !grid->dragging) return;
    grid->dragging = 0;
    damage_cell(grid, grid->drop_column, grid->drop_row);
    int moved = icon->column != grid->drop_column || icon->row != grid->drop_row;
    icon->column = grid->drop_column;
    icon->row = grid->drop_row;
    gui_widget_set_bounds(&icon->widget, gui_icon_grid_cell(grid, icon->column, icon->row));
    if(moved && grid->moved) grid->moved(icon, grid->data);
}

static void grid_paint(gui_widget_t *widget, gui_renderer_t *renderer,
                       gui_rect_t r, unsigned state) {
    (void)state;
    gui_icon_grid_t *grid = (gui_icon_grid_t *)widget;
    if(!grid->dragging) return;
    gui_rect_t cell = gui_icon_grid_cell(grid, grid->drop_column, grid->drop_row);
    cell.x += r.x;
    cell.y += r.y;
    gui_render_outline(renderer, (gui_rect_t){cell.x + 2, cell.y + 2, cell.w - 4, cell.h - 4},
                       grid->drop_color);
    gui_render_outline(renderer, (gui_rect_t){cell.x + 3, cell.y + 3, cell.w - 6, cell.h - 6},
                       grid->drop_color);
}

static int grid_event(gui_widget_t *widget, const gui_event_t *event) {
    gui_icon_grid_t *grid = (gui_icon_grid_t *)widget;
    if(event->type == GUI_BUTTON && event->code == BTN_LEFT) {
        if(event->value) press(grid, event->x, event->y);
        else release(grid);
        return 1;
    }
    if(event->type == GUI_MOTION && grid->drag) {
        /* The release went elsewhere (focus lost): drop where it is. */
        if(!(event->code & LEFT_HELD)) release(grid);
        else drag_to(grid, event->x, event->y);
        return 1;
    }
    return 0;
}

void gui_icon_grid_init(gui_icon_grid_t *grid, int cell_width, int cell_height, int margin) {
    static const gui_widget_ops_t ops = {.paint = grid_paint, .event = grid_event,
                                         .ignores_state = 1, .drags = 1};
    *grid = (gui_icon_grid_t){.cell_width = cell_width > 0 ? cell_width : 1,
                             .cell_height = cell_height > 0 ? cell_height : 1,
                             .margin = margin, .drop_color = 0x9CC3FF};
    gui_widget_init(&grid->widget, &ops, (gui_rect_t){0});
}
