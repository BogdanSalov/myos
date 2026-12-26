/*
 * Handles: the system calls of kernel/include/shared/handle.h (-1 and errno on error)
 */

#include <stdlib.h>
#include <handle.h>
#include <system_calls.h>

int h_close(int h) {
    return (int) syscall5(SYS_H_CLOSE, h, 0, 0, 0, 0);
}

int h_duplicate(int h, uint32_t rights) {
    return (int) syscall5(SYS_H_DUPLICATE, h, rights, 0, 0, 0);
}

int h_replace(int h, uint32_t rights) {
    return (int) syscall5(SYS_H_REPLACE, h, rights, 0, 0, 0);
}

int h_wait_one(int h, uint32_t signals, int64_t timeout_ns, uint32_t *observed) {
    return (int) syscall5(SYS_H_WAIT_ONE, h, signals, (long) timeout_ns, (long) observed, 0);
}

int h_wait_many(h_wait_item_t *items, int count, int64_t timeout_ns) {
    return (int) syscall5(SYS_H_WAIT_MANY, (long) items, count, (long) timeout_ns, 0, 0);
}

int h_signal(int h, uint32_t clear, uint32_t set) {
    return (int) syscall5(SYS_H_SIGNAL, h, clear, set, 0, 0);
}

static int query(int h, uint32_t topic, void *buf, size_t size, uint32_t counts[2]) {
    return (int) syscall5(SYS_OBJECT_QUERY, h, topic, (long) buf, (long) size, (long) counts);
}

int h_info(int h, mx_object_info_t *info) {
    return query(h, MX_INFO_OBJECT, info, sizeof(*info), NULL);
}

void *h_query_list(int h, uint32_t topic, uint32_t *count) {
    size_t rec = MX_INFO_RECORD_SIZE(topic);
    uint32_t n[2] = {0, 0};
    *count = 0;
    if(query(h, topic, NULL, 0, n) < 0)
        return NULL;
    // It can grow meanwhile. calloc: text (MX_INFO_LOG) ends with a 0
    for(;;) {
        uint32_t room = n[1] + n[1] / 8 + 4;
        char *buf = calloc(room + 1, rec);
        if(buf == NULL)
            return NULL;
        if(query(h, topic, buf, room * rec, n) < 0) {
            free(buf);
            return NULL;
        }
        if(n[1] <= room) {
            *count = n[0];
            return buf;
        }
        free(buf);
    }
}

int h_event_create(uint32_t flags) {
    return (int) syscall5(SYS_EVENT_CREATE, flags, 0, 0, 0, 0);
}

int h_timer_create(uint32_t flags) {
    return (int) syscall5(SYS_TIMER_CREATE, flags, 0, 0, 0, 0);
}

int h_timer_set(int h, int64_t deadline_ns, int64_t period_ns, uint32_t flags) {
    return (int) syscall5(SYS_TIMER_SET, h, (long) deadline_ns, (long) period_ns, flags, 0);
}

int h_timer_cancel(int h) {
    return (int) syscall5(SYS_TIMER_CANCEL, h, 0, 0, 0, 0);
}

int64_t h_timer_ack(int h) {
    return syscall5(SYS_TIMER_ACK, h, 0, 0, 0, 0);
}

int h_channel_create(uint32_t flags, int out[2]) {
    return (int) syscall5(SYS_CHANNEL_CREATE, flags, (long) out, 0, 0, 0);
}

int h_channel_write(int h, const void *bytes, uint32_t nbytes, const int32_t *handles, uint32_t nhandles) {
    return (int) syscall5(SYS_CHANNEL_WRITE, h, (long) bytes, nbytes, (long) handles, nhandles);
}

int h_channel_read(int h, void *bytes, uint32_t nbytes, int32_t *handles, uint32_t nhandles,
                   uint32_t *actual_bytes, uint32_t *actual_handles) {
    h_channel_read_args_t a = { bytes, handles, nbytes, nhandles, 0, 0 };
    int r = (int) syscall5(SYS_CHANNEL_READ, h, (long) &a, 0, 0, 0);
    // The sizes also come with EMSGSIZE (a bigger buffer is needed)
    if(actual_bytes)
        *actual_bytes = a.actual_bytes;
    if(actual_handles)
        *actual_handles = a.actual_handles;
    return r;
}

int h_vmo_from_fd(int fd) {
    return (int) syscall5(SYS_VMO_FROM_FD, fd, 0, 0, 0, 0);
}

int h_vmo_create(uint64_t size, uint32_t flags) {
    return (int) syscall5(SYS_VMO_CREATE, (long) size, flags, 0, 0, 0);
}

int64_t h_vmo_read(int h, void *buf, uint64_t off, uint64_t len) {
    return syscall5(SYS_VMO_READ, h, (long) buf, (long) off, (long) len, 0);
}

int64_t h_vmo_write(int h, const void *buf, uint64_t off, uint64_t len) {
    return syscall5(SYS_VMO_WRITE, h, (long) buf, (long) off, (long) len, 0);
}

int h_vmo_get_size(int h, uint64_t *size) {
    return (int) syscall5(SYS_VMO_GET_SIZE, h, (long) size, 0, 0, 0);
}

void *h_vmo_map(int h, void *addr, uint64_t len, int prot, int flags, uint64_t off) {
    return (void *) syscall6(SYS_VMO_MAP, h, (long) addr, (long) len, prot, flags, (long) off);
}

int h_from_fd(int fd, uint32_t rights) {
    return (int) syscall5(SYS_H_FROM_FD, fd, rights, 0, 0, 0);
}

int fd_from_h(int h, int flags) {
    return (int) syscall5(SYS_FD_FROM_H, h, flags, 0, 0, 0);
}

int h_process_self(void) {
    return (int) syscall5(SYS_PROCESS_SELF, 0, 0, 0, 0, 0);
}

int h_thread_self(void) {
    return (int) syscall5(SYS_THREAD_SELF, 0, 0, 0, 0, 0);
}

int h_process_spawn(const char *path, char *const argv[], char *const envp[],
                    const int32_t *handles, uint32_t nhandles, uint32_t flags) {
    return (int) syscall6(SYS_PROCESS_SPAWN, (long) path, (long) argv, (long) envp, (long) handles,
                          nhandles, flags);
}

int h_process_kill(int h) {
    return (int) syscall5(SYS_PROCESS_KILL, h, 0, 0, 0, 0);
}

int h_process_info(int h, mx_process_info_t *info) {
    return query(h, MX_INFO_PROCESS, info, sizeof(*info), NULL);
}

int h_thread_info(int h, mx_thread_info_t *info) {
    return query(h, MX_INFO_THREAD, info, sizeof(*info), NULL);
}

int h_startup_handles(int32_t *out, uint32_t max) {
    return (int) syscall5(SYS_STARTUP_HANDLES, (long) out, max, 0, 0, 0);
}
