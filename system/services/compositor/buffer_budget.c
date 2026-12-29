/* Admission control for mapped window surfaces. Account by page-rounded
 * mapping size, not unique physical VMO bytes: aliases still cost mappings.
 * Derive usage from the authoritative slots so failed attachments, client
 * teardown and recursive destruction cannot leave stale quota counters. */
#include <errno.h>
#include "compositor.h"

static uint64_t size_bytes(int w, int h) {
    return ((uint64_t)w * h * 4 + 4095u) & ~4095ULL;
}

static uint64_t charge(const buffer_t *b) {
    return b->pixels ? size_bytes(b->w, b->h) : 0;
}

uint64_t buffer_mapped_bytes(const client_t *client) {
    uint64_t total = 0;
    for(int i = 0; i < desk.capacity; i++) {
        const window_t *w = &desk.win[i];
        if(!w->used || (client && w->owner != client)) continue;
        for(int j = 0; j < GUI_BUFFERS; j++)
            total += charge(&w->buf[j]);
    }
    return total;
}

int buffer_budget_check(const client_t *client, const buffer_t *replaced, int w, int h) {
    if(!client || w <= 0 || h <= 0 || w > GUI_MAX_W || h > GUI_MAX_H)
        return EINVAL;
    uint64_t total = 0, own = 0, wanted = size_bytes(w, h);
    for(int i = 0; i < desk.capacity; i++) {
        const window_t *win = &desk.win[i];
        if(!win->used) continue;
        for(int j = 0; j < GUI_BUFFERS; j++) {
            const buffer_t *b = &win->buf[j];
            if(b == replaced && win->owner == client) continue;
            uint64_t bytes = charge(b);
            total += bytes;
            if(win->owner == client) own += bytes;
        }
    }
    uint64_t global_limit = BUFFER_GLOBAL_LIMIT -
                            (client->trusted ? 0 : BUFFER_SHELL_RESERVE);
    if(own + wanted > BUFFER_CLIENT_LIMIT || total + wanted > global_limit)
        return ENOMEM;
    return 0;
}
