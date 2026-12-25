#include <errno.h>
#include <string.h>
#include <libsys.h>
#include "compositor_internal.h"

int compositor_client_send(window_t *w, gui_msg_t *m) {
    m->win = w->id;
    mx_handle_t channel = w->owner ? w->owner->h : MX_HANDLE_INVALID;
    if(channel == MX_HANDLE_INVALID) {
        errno = EPIPE;
        return -1;
    }
    return h_channel_write(channel, m, sizeof(*m), 0, 0);
}

int compositor_client_send_simple(window_t *w, uint32_t type, int x, int y,
                                   uint32_t code, int value) {
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.x = x;
    m.y = y;
    m.code = code;
    m.value = value;
    return compositor_client_send(w, &m);
}

int compositor_client_find_window(const window_t *windows, const client_t *client,
                                  uint32_t id) {
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(windows[i].used && windows[i].id == id && windows[i].owner == client)
            return i;
    return -1;
}

int compositor_client_find_id(const window_t *windows, uint32_t id) {
    for(int i = 0; i < MAX_WINDOWS; i++)
        if(id && windows[i].used && windows[i].id == id)
            return i;
    return -1;
}

void compositor_client_send_error(client_t *client, uint32_t err, uint32_t request) {
    if(!client || client->h == MX_HANDLE_INVALID)
        return;
    gui_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GUI_ERROR;
    m.code = err;
    m.value = (int32_t) request;
    h_channel_write(client->h, &m, sizeof(m), 0, 0);
}
