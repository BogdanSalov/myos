/* Connections: the table and the queue of events to each client */

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <myos.h>
#include "compositor.h"

/*
 * A channel holds a limited number of messages. A client that is busy for a
 * while must still learn its state afterwards, so what doesn't fit waits here:
 * states only as their last value, input up to a limit (presses and motion
 * nobody reads are dropped, releases are not). One that never reads is dropped
 */
#define OUT_INPUT_MAX   256
#define OUT_MAX         4096

client_t clients[MAX_CLIENTS];

static void out_remove(client_t *c, uint32_t i) {
    mx_handle_close(c->out[i].handle);
    memmove(&c->out[i], &c->out[i + 1], (--c->out_count - i) * sizeof(*c->out));
}

client_t *client_add(mx_handle_t channel, int trusted) {
    client_t *c = NULL;
    if(trusted)
        c = &clients[0];
    else
        for(int i = 1; i < MAX_CLIENTS && !c; i++)
            if(!clients[i].active)
                c = &clients[i];
    if(!c || c->active)
        return NULL;
    *c = (client_t){ .active = 1, .trusted = trusted, .h = channel, .connected = ticks() };
    return c;
}

void client_drop(client_t *c) {
    if(!c->active)
        return;
    c->watch = 0;
    c->dead = 1;                // nothing more is sent to it
    for(int i = 0; i < desk.capacity; i++)
        if(desk.win[i].used && desk.win[i].owner == c)
            policy_remove(i);
    mx_handle_close(c->h);
    while(c->out_count)
        out_remove(c, c->out_count - 1);
    free(c->out);
    drag_offer_clear(&c->offer);
    *c = (client_t){ .h = MX_HANDLE_INVALID };
}

void clients_drop_dead(void) {
    for(int i = 0; i < MAX_CLIENTS; i++)
        if(clients[i].active && clients[i].dead) {
            client_drop(&clients[i]);
            i = -1;             // telling the others may have ended one of them
        }
}

// m says all that the older message old did
static int replaces(const gui_msg_t *m, const gui_msg_t *old) {
    if(m->type == GUI_WINDOW_GONE)
        return old->type == GUI_WINDOW && old->code == m->code;
    if(m->type != old->type)
        return 0;
    switch(m->type) {
        case GUI_STATE:
        case GUI_RESIZE:
        case GUI_FOCUS:
        case GUI_FRAME:
        case GUI_ENTER:
        case GUI_DRAG_OVER:
            return m->win == old->win;
        case GUI_WINDOW:
            return m->code == old->code;
        case GUI_LAYOUT:
            return 1;
        default:
            return 0;
    }
}

// An input event for a client that is far behind: 1 if it can go
static int droppable(const client_t *c, const gui_msg_t *m) {
    if(m->type == GUI_MOTION || m->type == GUI_WHEEL || m->type == GUI_HOTKEY)
        return 1;
    if(m->type != GUI_KEY && m->type != GUI_BUTTON)
        return 0;
    if(m->value)
        return 1;
    // A release: unless its press was dropped too
    for(uint32_t i = c->out_count; i > 0; i--) {
        const gui_msg_t *old = &c->out[i - 1].m;
        if(old->type == m->type && old->win == m->win && old->code == m->code)
            return old->value == 0;
    }
    return 0;
}

static void enqueue(client_t *c, const gui_msg_t *m, mx_handle_t handle) {
    gui_msg_t *tail = &c->out[c->out_count - 1].m;
    if(tail->type == m->type && tail->win == m->win && tail->mods == m->mods) {
        if(m->type == GUI_MOTION && tail->code == m->code) {
            *tail = *m;
            return;
        }
        if(m->type == GUI_WHEEL && tail->x == m->x && tail->y == m->y) {
            tail->value += m->value;
            return;
        }
    }
    for(uint32_t i = 0; i < c->out_count; )
        if(replaces(m, &c->out[i].m))
            out_remove(c, i);
        else
            i++;
    if(c->out_count >= OUT_INPUT_MAX && droppable(c, m))
        return;
    if(c->out_count == c->out_size) {
        uint32_t size = c->out_size * 2;
        out_msg_t *out = size <= OUT_MAX ? realloc(c->out, size * sizeof(*out)) : NULL;
        if(!out) {
            printf("compositor: a client doesn't read its events, dropped\n");
            c->dead = 1;
            mx_handle_close(handle);
            return;
        }
        c->out = out;
        c->out_size = size;
    }
    c->out[c->out_count++] = (out_msg_t){ *m, handle };
}

void client_send_handle(client_t *c, const gui_msg_t *m, mx_handle_t handle) {
    if(!c || !c->active || c->dead) {
        mx_handle_close(handle);
        return;
    }
    if(c->out_count == 0) {
        mx_status_t st = mx_channel_write(c->h, m, sizeof(*m), &handle, handle != MX_HANDLE_INVALID);
        if(st == MX_OK)
            return;
        if(st == MX_ERR_SHOULD_WAIT && !c->out) {
            c->out_size = 64;
            c->out = malloc(c->out_size * sizeof(*c->out));
        }
        if(st != MX_ERR_SHOULD_WAIT || !c->out) {
            c->dead = 1;
            mx_handle_close(handle);
            return;
        }
        c->out[c->out_count++] = (out_msg_t){ *m, handle };
        return;
    }
    enqueue(c, m, handle);
}

void client_send(client_t *c, const gui_msg_t *m) {
    client_send_handle(c, m, MX_HANDLE_INVALID);
}

void client_flush(client_t *c) {
    uint32_t sent = 0;
    while(!c->dead && sent < c->out_count) {
        out_msg_t *o = &c->out[sent];
        mx_status_t st = mx_channel_write(c->h, &o->m, sizeof(o->m), &o->handle,
                                          o->handle != MX_HANDLE_INVALID);
        if(st == MX_ERR_SHOULD_WAIT)
            break;
        if(st != MX_OK)
            c->dead = 1;
        else
            sent++;
    }
    c->out_count -= sent;
    if(sent)
        memmove(c->out, c->out + sent, c->out_count * sizeof(*c->out));
}

void client_forget_window(client_t *c, uint32_t id) {
    for(uint32_t i = 0; i < c->out_count; )
        if(c->out[i].m.win == id && c->out[i].m.type != GUI_CREATED)
            out_remove(c, i);
        else
            i++;
}

void client_send_error(client_t *c, uint32_t err, uint32_t request, uint32_t win, int slot) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_ERROR;
    m.win = win;
    m.code = err;
    m.value = (int32_t) request;
    m.ch = (uint32_t) slot;
    client_send(c, &m);
}
