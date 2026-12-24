/*
 * libsys: the client side of init's service registry (libsys/svc.h)
 */

#include "sys.h"

// 0-terminated, 1 to MX_SVC_NAME_MAX - 1 characters
static int set_name(mx_svc_msg_t *m, const char *name) {
    if(name == 0 || name[0] == 0)
        return 0;
    uint32_t i = 0;
    for(; name[i]; i++) {
        if(i == MX_SVC_NAME_MAX - 1)
            return 0;
        m->name[i] = name[i];
    }
    for(; i < MX_SVC_NAME_MAX; i++)
        m->name[i] = 0;
    return 1;
}

// One request (give, if any, moves with it), one reply with a handle when it succeeded
static mx_status_t request(mx_handle_t root, uint32_t op, const char *name, mx_handle_t give, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    mx_svc_msg_t req = { op, 0, { 0 } };
    if(name && !set_name(&req, name))
        return MX_ERR_INVALID_ARGS;
    mx_svc_msg_t rep = { 0, 0, { 0 } };
    mx_handle_t h = MX_HANDLE_INVALID;
    mx_channel_call_args_t a = { &req, &give, sizeof(req), give != MX_HANDLE_INVALID, &rep, &h, sizeof(rep), 1 };
    uint32_t nb = 0, nh = 0;
    mx_status_t st = mx_channel_call(root, &a, MX_TIME_INFINITE, &nb, &nh);
    if(st != MX_OK)
        return st;
    if(nb != sizeof(rep) || rep.op != MX_SVC_REPLY) {
        if(nh)
            mx_handle_close(h);
        return MX_ERR_INVALID_ARGS;
    }
    if(rep.status != MX_OK || nh != 1) {
        if(nh)
            mx_handle_close(h);
        return rep.status != MX_OK ? rep.status : MX_ERR_INVALID_ARGS;
    }
    *out = h;
    return MX_OK;
}

mx_status_t mx_svc_root(mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    mx_handle_t h = mx_startup_handle(0);
    mx_object_info_t info;
    if(h == MX_HANDLE_INVALID || mx_object_get_info(h, &info) != MX_OK ||
       info.type != MX_OBJ_TYPE_CHANNEL)
        return MX_ERR_NOT_FOUND;
    *out = h;
    return MX_OK;
}

mx_status_t mx_svc_connect(mx_handle_t root, const char *name, mx_handle_t *out) {
    if(out)
        *out = MX_HANDLE_INVALID;
    if(name == 0)
        return MX_ERR_INVALID_ARGS;
    return request(root, MX_SVC_CONNECT, name, MX_HANDLE_INVALID, out);
}

mx_status_t mx_svc_register(mx_handle_t root, const char *name, mx_handle_t *out) {
    if(out)
        *out = MX_HANDLE_INVALID;
    if(name == 0)
        return MX_ERR_INVALID_ARGS;
    return request(root, MX_SVC_REGISTER, name, MX_HANDLE_INVALID, out);
}

mx_status_t mx_svc_clone(mx_handle_t root, mx_handle_t *out) {
    return request(root, MX_SVC_CLONE, 0, MX_HANDLE_INVALID, out);
}

mx_status_t mx_svc_clone_as(mx_handle_t root, mx_handle_t subject, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    mx_handle_t give;
    mx_status_t st = mx_handle_duplicate(subject, MX_RIGHT_SAME_RIGHTS, &give);
    if(st != MX_OK)
        return st;
    st = request(root, MX_SVC_CLONE, 0, give, out);
    if(st != MX_OK)
        mx_handle_close(give);      // not sent: still here
    return st;
}

mx_status_t mx_svc_accept(mx_handle_t service, mx_duration_t timeout, mx_handle_t *out) {
    mx_handle_t subject;
    mx_status_t st = mx_svc_accept_client(service, timeout, out, &subject);
    if(st == MX_OK && subject != MX_HANDLE_INVALID)
        mx_handle_close(subject);
    return st;
}

mx_status_t mx_svc_accept_client(mx_handle_t service, mx_duration_t timeout, mx_handle_t *out,
                                 mx_handle_t *subject) {
    if(out == 0 || subject == 0)
        return MX_ERR_INVALID_ARGS;
    *out = *subject = MX_HANDLE_INVALID;
    mx_time_t deadline = timeout < 0 ? 0 : mx_deadline_after(timeout);
    while(1) {
        mx_duration_t remaining = timeout;
        if(timeout >= 0) {
            mx_time_t now = mx_clock_get_monotonic();
            remaining = now >= deadline ? 0 : deadline - now;
        }
        mx_svc_msg_t m;
        mx_handle_t h[2] = { MX_HANDLE_INVALID, MX_HANDLE_INVALID };
        uint32_t nb = 0, nh = 0;
        mx_status_t st = mx_channel_read_wait(service, &m, sizeof(m), h, 2, remaining, &nb, &nh);
        if(st != MX_OK)
            return st;
        if(nb == sizeof(m) && m.op == MX_SVC_CONNECT && nh >= 1) {
            *out = h[0];
            *subject = h[1];
            return MX_OK;
        }
        // Drop unrelated messages without extending the caller's timeout.
        for(uint32_t i = 0; i < nh; i++)
            mx_handle_close(h[i]);
        if(timeout >= 0 && mx_clock_get_monotonic() >= deadline)
            return MX_ERR_TIMED_OUT;
    }
}
