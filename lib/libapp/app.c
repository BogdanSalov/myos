/* Client-side API for appd. */
#include <app.h>
#include <string.h>
#include <stddef.h>

static mx_status_t app_call(app_client_t *client, const app_request_t *request,
                            const int32_t *handles, uint32_t nhandles,
                            app_reply_t *reply, uint32_t *actual) {
    if(client == 0 || client->channel == MX_HANDLE_INVALID || request == 0 || reply == 0)
        return MX_ERR_INVALID_ARGS;

    if(nhandles > MX_CHANNEL_MAX_HANDLES || (nhandles && handles == 0))
        return MX_ERR_INVALID_ARGS;
    uint32_t request_size = offsetof(app_request_t, target) + APP_TARGET_SHORT_MAX;
    if(request->op == APP_OP_OPEN && strlen(request->target) >= APP_TARGET_SHORT_MAX)
        request_size = sizeof(*request);
    mx_channel_call_args_t args = {
        request, handles, request_size, nhandles,
        reply, 0, sizeof(*reply), 0
    };
    uint32_t bytes = 0, actual_handles = 0;
    mx_status_t st = mx_channel_call(client->channel, &args, MX_TIME_INFINITE, &bytes, &actual_handles);
    if(st != MX_OK)
        return st;
    if(actual_handles != 0 || bytes < offsetof(app_reply_t, data) || reply->op != request->op)
        return MX_ERR_INVALID_ARGS;
    if(actual)
        *actual = bytes;
    return reply->status;
}

mx_status_t app_connect(mx_handle_t registry, app_client_t *client) {
    if(client == 0)
        return MX_ERR_INVALID_ARGS;
    client->channel = MX_HANDLE_INVALID;
    client->event_channel = MX_HANDLE_INVALID;
    /* No registry given: use the one this process was started with. */
    if(registry == MX_HANDLE_INVALID) {
        mx_status_t st = mx_svc_root(&registry);
        if(st != MX_OK)
            return st;
    }
    return mx_svc_connect(registry, APP_SERVICE_NAME, &client->channel);
}

void app_disconnect(app_client_t *client) {
    if(client == 0)
        return;
    mx_handle_close(client->event_channel);
    mx_handle_close(client->channel);
    client->event_channel = MX_HANDLE_INVALID;
    client->channel = MX_HANDLE_INVALID;
}

mx_status_t app_list(app_client_t *client, app_entry_t *out, uint32_t capacity, uint32_t *count) {
    app_request_t req;
    app_reply_t reply;
    uint32_t bytes = 0;
    memset(&req, 0, sizeof(req));
    req.op = APP_OP_LIST;
    mx_status_t st = app_call(client, &req, 0, 0, &reply, &bytes);
    if(st != MX_OK)
        return st;
    if(reply.count > APP_MAX_APPS || bytes < offsetof(app_reply_t, data) + reply.count * sizeof(app_entry_t))
        return MX_ERR_INVALID_ARGS;
    if(count)
        *count = reply.count;
    if(reply.count > capacity)
        return MX_ERR_BUFFER_TOO_SMALL;
    if(reply.count && out == 0)
        return MX_ERR_INVALID_ARGS;
    if(reply.count)
        memcpy(out, reply.data.apps, reply.count * sizeof(app_entry_t));
    return MX_OK;
}

mx_status_t app_get(app_client_t *client, const char *id, app_entry_t *out) {
    app_request_t req;
    app_reply_t reply;
    uint32_t bytes = 0;
    if(id == 0 || out == 0 || strlen(id) >= sizeof(req.id))
        return MX_ERR_INVALID_ARGS;
    memset(&req, 0, sizeof(req));
    req.op = APP_OP_GET;
    strcpy(req.id, id);
    mx_status_t st = app_call(client, &req, 0, 0, &reply, &bytes);
    if(st != MX_OK)
        return st;
    if(bytes < offsetof(app_reply_t, data) + sizeof(app_entry_t))
        return MX_ERR_INVALID_ARGS;
    *out = reply.data.app;
    return MX_OK;
}

mx_status_t app_launch_with_handles(app_client_t *client, const char *id,
                                    const int32_t *handles, uint32_t nhandles, int32_t *pid) {
    app_request_t req;
    app_reply_t reply;
    uint32_t bytes = 0;
    if(id == 0 || strlen(id) >= sizeof(req.id) ||
       nhandles > MX_CHANNEL_MAX_HANDLES || (nhandles && handles == 0))
        return MX_ERR_INVALID_ARGS;
    memset(&req, 0, sizeof(req));
    req.op = APP_OP_LAUNCH;
    strcpy(req.id, id);
    mx_status_t st = app_call(client, &req, handles, nhandles, &reply, &bytes);
    if(st != MX_OK)
        return st;
    if(bytes < offsetof(app_reply_t, data) + sizeof(reply.data.launch))
        return MX_ERR_INVALID_ARGS;
    if(pid)
        *pid = reply.data.launch.pid;
    return MX_OK;
}

mx_status_t app_launch(app_client_t *client, const char *id, int32_t *pid) {
    return app_launch_with_handles(client, id, 0, 0, pid);
}

mx_status_t app_list_running(app_client_t *client, app_instance_t *out,
                             uint32_t capacity, uint32_t *count) {
    app_request_t req;
    app_reply_t reply;
    uint32_t bytes = 0;
    memset(&req, 0, sizeof(req));
    req.op = APP_OP_LIST_RUNNING;
    mx_status_t st = app_call(client, &req, 0, 0, &reply, &bytes);
    if(st != MX_OK)
        return st;
    if(reply.count > APP_MAX_INSTANCES ||
       bytes < offsetof(app_reply_t, data) + reply.count * sizeof(app_instance_t))
        return MX_ERR_INVALID_ARGS;
    if(count)
        *count = reply.count;
    if(reply.count > capacity)
        return MX_ERR_BUFFER_TOO_SMALL;
    if(reply.count && out == 0)
        return MX_ERR_INVALID_ARGS;
    if(reply.count)
        memcpy(out, reply.data.instances, reply.count * sizeof(app_instance_t));
    return MX_OK;
}

mx_status_t app_terminate(app_client_t *client, int32_t pid) {
    app_request_t req;
    app_reply_t reply;
    memset(&req, 0, sizeof(req));
    req.op = APP_OP_TERMINATE;
    req.value = pid;
    return app_call(client, &req, 0, 0, &reply, 0);
}

mx_status_t app_refresh(app_client_t *client) {
    app_request_t req;
    app_reply_t reply;
    memset(&req, 0, sizeof(req));
    req.op = APP_OP_REFRESH;
    return app_call(client, &req, 0, 0, &reply, 0);
}

mx_status_t app_open(app_client_t *client, const char *target) {
    app_request_t req;
    app_reply_t reply;
    if(target == 0 || strlen(target) >= sizeof(req.target))
        return MX_ERR_INVALID_ARGS;
    memset(&req, 0, sizeof(req));
    req.op = APP_OP_OPEN;
    strcpy(req.target, target);
    return app_call(client, &req, 0, 0, &reply, 0);
}

mx_status_t app_subscribe(app_client_t *client) {
    app_request_t req;
    app_reply_t reply;
    mx_handle_t event_client = MX_HANDLE_INVALID;
    mx_handle_t event_server = MX_HANDLE_INVALID;
    mx_status_t st;

    if(client == 0 || client->channel == MX_HANDLE_INVALID)
        return MX_ERR_INVALID_ARGS;
    if(client->event_channel != MX_HANDLE_INVALID)
        return MX_ERR_ALREADY_EXISTS;

    st = mx_channel_create(0, &event_client, &event_server);
    if(st != MX_OK)
        return st;

    memset(&req, 0, sizeof(req));
    req.op = APP_OP_SUBSCRIBE;
    st = app_call(client, &req, &event_server, 1, &reply, 0);
    if(st != MX_OK) {
        /* If the request was delivered, closing this end makes appd observe
         * PEER_CLOSED; otherwise it simply releases our untransferred end. */
        mx_handle_close(event_server);
        mx_handle_close(event_client);
        return st;
    }

    /* The server endpoint moved to appd with the request. */
    client->event_channel = event_client;
    return MX_OK;
}

mx_status_t app_event_read(app_client_t *client, app_event_t *event) {
    uint32_t bytes = 0, handles = 0;
    if(client == 0 || event == 0 ||
       client->event_channel == MX_HANDLE_INVALID)
        return MX_ERR_BAD_HANDLE;
    mx_status_t st = mx_channel_read(client->event_channel, event, sizeof(*event),
                                     0, 0, &bytes, &handles);
    if(st != MX_OK)
        return st;
    if(bytes != sizeof(*event) || handles != 0 ||
       event->type != APP_EVENT_CATALOG_CHANGED)
        return MX_ERR_INVALID_ARGS;
    return MX_OK;
}

/* Turn the preserved Exec arguments into argv. Quotes and backslash escapes
 * are supported; shell expansion and Desktop field codes intentionally are not. */
int app_split_exec(char *s, char **argv, int max) {
    int argc = 0;
    char *p = s;
    while(*p) {
        char *out, *next;
        int quoted = 0;
        while(*p == ' ' || *p == '\t')
            p++;
        if(!*p)
            break;
        if(argc >= max - 1)
            return -1;
        argv[argc++] = out = p;
        while(*p) {
            if(*p == '"') {
                quoted = !quoted;
                p++;
            } else if(!quoted && (*p == ' ' || *p == '\t')) {
                break;
            } else {
                if(*p == '\\' && p[1])
                    p++;
                *out++ = *p++;
            }
        }
        if(quoted)
            return -1;
        next = *p ? p + 1 : p;
        *out = 0;
        p = next;
    }
    argv[argc] = 0;
    return argc;
}
