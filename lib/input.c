/*
 * Input channels (include/lib/input.h): reading whole messages, asking a
 * device for its information, injecting events
 */

#include <types.h>
#include <lib/string.h>
#include <lib/errno.h>
#include <lib/input.h>
#include <libsys.h>

int input_read(mx_handle_t h, input_msg_t *m) {
    while(1) {
        mx_handle_t hv[4];
        uint32_t nb = 0, nh = 0;
        mx_status_t st = mx_channel_read(h, m, sizeof(*m), hv, 4, &nb, &nh);
        if(st == MX_ERR_SHOULD_WAIT)
            return 0;
        if(st == MX_ERR_BUFFER_TOO_SMALL) {
            // Not an input message: thrown away, or it would block the rest
            uint8_t junk[256];
            if(nb <= sizeof(junk) && nh <= 4 &&
               mx_channel_read(h, junk, sizeof(junk), hv, 4, &nb, &nh) == MX_OK) {
                for(uint32_t i = 0; i < nh; i++)
                    mx_handle_close(hv[i]);
                continue;
            }
        }
        if(st != MX_OK) {
            errno = -st;
            return -1;
        }
        for(uint32_t i = 0; i < nh; i++)
            mx_handle_close(hv[i]);
        if(nb < INPUT_MSG_HDR)
            continue;
        if(m->type == INPUT_MSG_EVENTS && m->count >= 1 && m->count <= INPUT_MSG_MAX_EVENTS &&
           nb == INPUT_MSG_SIZE(m->count))
            return 1;
        if(m->type == INPUT_MSG_INFO && nb == INPUT_INFO_SIZE) {
            m->count = 0;
            return 1;
        }
    }
}

static int msg_send(mx_handle_t h, const void *m, uint32_t size) {
    mx_status_t st = mx_channel_write(h, m, size, NULL, 0);
    if(st != MX_OK) {
        errno = -st;
        return -1;
    }
    return 0;
}

int input_inject(mx_handle_t h, const input_event_t *ev, int n) {
    if(n < 1 || n > INPUT_MSG_MAX_EVENTS) {
        errno = EINVAL;
        return -1;
    }
    input_msg_t m;
    m.type = INPUT_MSG_EVENTS;
    m.count = n;
    memcpy(m.ev, ev, n * sizeof(input_event_t));
    return msg_send(h, &m, INPUT_MSG_SIZE(n));
}

int input_get_info(mx_handle_t h) {
    uint32_t m[2] = { INPUT_MSG_GET_INFO, 0 };
    return msg_send(h, m, sizeof(m));
}
