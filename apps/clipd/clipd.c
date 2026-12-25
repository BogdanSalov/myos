/*
 * clipd: the clipboard shared by all programs (service "clipboard", protocol and
 * client library in lib/libclipboard).
 *
 * It holds what was copied last, so it outlives the program that copied it.
 * The contents are VMOs. SET is copied into a VMO of clipd's own (the sender
 * may keep a writable handle to the one it sent), GET hands out a read-only
 * handle to it.
 *
 * Every subject has its own clipboard: programs of one user never see what
 * another one copied. The sessions of a user share a subject, so the consoles
 * and the desktop share the clipboard too.
 */
#include <stdio.h>
#include <string.h>
#include <libsys.h>
#include <clipboard.h>

#define MAX_CLIENTS     32
#define MAX_PER_SUBJECT 12      // connections, so that one user can't take them all
#define MAX_BOARDS      8       // subjects with something copied; the oldest goes first

typedef struct {
    mx_handle_t channel;        // MX_HANDLE_INVALID: a free place
    mx_koid_t subject;          // 0: the system
} client_t;

typedef struct {
    mx_handle_t vmo;            // MX_HANDLE_INVALID: a free place
    mx_koid_t subject;
    uint32_t format, size;
    uint64_t used;              // order of the last SET
} board_t;

static client_t clients[MAX_CLIENTS];
static board_t boards[MAX_BOARDS];
static uint64_t set_count;

static board_t *find_board(mx_koid_t subject) {
    for(int i = 0; i < MAX_BOARDS; i++)
        if(boards[i].vmo != MX_HANDLE_INVALID && boards[i].subject == subject)
            return &boards[i];
    return NULL;
}

static void clear_board(board_t *b) {
    if(b == NULL)
        return;
    mx_handle_close(b->vmo);
    memset(b, 0, sizeof(*b));
    b->vmo = MX_HANDLE_INVALID;
}

// A private copy of the first size bytes of from
static mx_status_t copy_vmo(mx_handle_t from, uint32_t size, mx_handle_t *out) {
    static char buf[64 * 1024];
    uint64_t have = 0;
    mx_handle_t to = MX_HANDLE_INVALID;
    mx_status_t st = mx_vmo_get_size(from, &have);
    if(st == MX_OK && have < size)
        st = MX_ERR_INVALID_ARGS;
    if(st == MX_OK)
        st = mx_vmo_create(size, 0, &to);
    for(uint32_t off = 0; st == MX_OK && off < size; ) {
        uint32_t n = size - off < sizeof(buf) ? size - off : sizeof(buf);
        uint64_t done = 0;
        st = mx_vmo_read(from, buf, off, n, &done);
        if(st == MX_OK && done == n)
            st = mx_vmo_write(to, buf, off, n, &done);
        if(st == MX_OK && done != n)
            st = MX_ERR_NO_MEMORY;
        off += n;
    }
    if(st != MX_OK) {
        mx_handle_close(to);
        return st;
    }
    *out = to;
    return MX_OK;
}

static mx_status_t set(mx_koid_t subject, const clipboard_msg_t *req, mx_handle_t from) {
    if(req->size > CLIPBOARD_MAX_SIZE || req->format == 0 || (req->size != 0) != (from != MX_HANDLE_INVALID))
        return MX_ERR_INVALID_ARGS;
    board_t *b = find_board(subject);
    if(req->size == 0) {
        clear_board(b);
        return MX_OK;
    }
    mx_handle_t vmo;
    mx_status_t st = copy_vmo(from, req->size, &vmo);
    if(st != MX_OK)
        return st;              // the old contents stay
    if(b == NULL) {
        b = &boards[0];
        for(int i = 0; i < MAX_BOARDS && b->vmo != MX_HANDLE_INVALID; i++)
            if(boards[i].vmo == MX_HANDLE_INVALID || boards[i].used < b->used)
                b = &boards[i];
    }
    clear_board(b);
    *b = (board_t) { vmo, subject, req->format, req->size, ++set_count };
    return MX_OK;
}

// Answers one request; 0: the client is to be dropped
static int serve(client_t *c) {
    clipboard_msg_t req;
    mx_handle_t got = MX_HANDLE_INVALID, give = MX_HANDLE_INVALID;
    uint32_t bytes = 0, handles = 0;
    // More handles than one: BUFFER_TOO_SMALL, and the client is dropped
    mx_status_t st = mx_channel_read(c->channel, &req, sizeof(req), &got, 1, &bytes, &handles);
    if(st != MX_OK)
        return 0;
    if(!handles)
        got = MX_HANDLE_INVALID;
    if(bytes != sizeof(req)) {
        mx_handle_close(got);
        return 0;
    }
    clipboard_msg_t reply = { req.op, MX_OK, req.format, 0 };
    board_t *b = find_board(c->subject);
    if(b && b->format != req.format)
        b = NULL;
    switch(req.op) {
        case CLIPBOARD_OP_SET:
            reply.status = set(c->subject, &req, got);
            break;
        case CLIPBOARD_OP_GET:
            reply.status = b ? mx_handle_duplicate(b->vmo, MX_RIGHT_READ | MX_RIGHT_MAP | MX_RIGHT_TRANSFER, &give)
                             : MX_ERR_NOT_FOUND;
            break;
        case CLIPBOARD_OP_INFO:
            reply.status = b ? MX_OK : MX_ERR_NOT_FOUND;
            break;
        default:
            reply.status = MX_ERR_INVALID_ARGS;
    }
    if(req.op != CLIPBOARD_OP_SET && reply.status == MX_OK)
        reply.size = b->size;
    mx_handle_close(got);
    if(reply.status != MX_OK)
        give = MX_HANDLE_INVALID;
    if(mx_channel_write(c->channel, &reply, sizeof(reply), &give, give != MX_HANDLE_INVALID) != MX_OK) {
        mx_handle_close(give);
        return 0;
    }
    return 1;
}

static void accept_clients(mx_handle_t service) {
    client_t c;
    mx_handle_t subject;
    while(mx_svc_accept_client(service, 0, &c.channel, &subject) == MX_OK) {
        mx_subject_info_t info;
        mx_status_t st = MX_OK;
        c.subject = 0;
        if(subject != MX_HANDLE_INVALID) {
            st = mx_subject_get_info(subject, &info);
            c.subject = info.koid;
            mx_handle_close(subject);
        }
        int slot = -1, same = 0;
        for(int i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].channel == MX_HANDLE_INVALID)
                slot = i;
            else if(clients[i].subject == c.subject)
                same++;
        }
        if(st != MX_OK || slot < 0 || same >= MAX_PER_SUBJECT)
            mx_handle_close(c.channel);
        else
            clients[slot] = c;
    }
}

int main(void) {
    mx_handle_t registry, service;
    for(int i = 0; i < MAX_CLIENTS; i++)
        clients[i].channel = MX_HANDLE_INVALID;
    for(int i = 0; i < MAX_BOARDS; i++)
        boards[i].vmo = MX_HANDLE_INVALID;
    mx_status_t st = mx_svc_root(&registry);
    if(st == MX_OK)
        st = mx_svc_register(registry, CLIPBOARD_SERVICE_NAME, &service);
    if(st != MX_OK) {
        fprintf(stderr, "clipd: can't register service '%s': %s\n", CLIPBOARD_SERVICE_NAME, strerror(-st));
        return 1;
    }
    for(;;) {
        mx_waitset_t ws;
        mx_wait_result_t ready[1 + MAX_CLIENTS];
        uint32_t count = 0;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws, service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, MAX_CLIENTS);
        for(int i = 0; i < MAX_CLIENTS; i++)
            if(clients[i].channel != MX_HANDLE_INVALID)
                mx_waitset_add(&ws, clients[i].channel, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, i);
        st = mx_waitset_wait(&ws, MX_TIME_INFINITE, ready, 1 + MAX_CLIENTS, &count);
        if(st == MX_ERR_INTERRUPTED)
            continue;
        if(st != MX_OK) {
            mx_nanosleep(MX_MSEC(50));      // out of memory for the moment
            continue;
        }
        for(uint32_t i = 0; i < count; i++) {
            if(ready[i].cookie == MAX_CLIENTS) {
                if(ready[i].pending & MX_SIGNAL_READABLE) {
                    accept_clients(service);
                } else {
                    fprintf(stderr, "clipd: service registry disconnected\n");
                    return 1;
                }
                continue;
            }
            client_t *c = &clients[ready[i].cookie];
            if(!(ready[i].pending & MX_SIGNAL_READABLE) || !serve(c)) {
                mx_handle_close(c->channel);
                c->channel = MX_HANDLE_INVALID;
            }
        }
    }
}
