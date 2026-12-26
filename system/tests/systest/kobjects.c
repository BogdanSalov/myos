/*
 * systest: timer, channel and memory object handles, through libsys
 * (<libsys.h>: mx_* calls with status codes). test_kobjects(self, check) is
 * called by main in systest.c
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <futex.h>
#include <libsys.h>
#include <handle.h>
#include <net/if.h>
#include <net/netctl.h>

typedef void (*check_fn)(char *what, int ok);
static check_fn check;

static int64_t mono_ns() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void sleep_ms(long ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    while(nanosleep(&ts, &ts) == -1 && errno == EINTR);
}

static int wait_status(int pid) {
    int status = -1;
    if(pid <= 0 || waitpid(pid, &status, 0) != pid)
        return -12345;
    return WIFSIGNALED(status) ? -1000 - WTERMSIG(status) : WEXITSTATUS(status);
}

/*
 * Shorthands that give the new handle or count (> 0), or the status (< 0),
 * so checks stay one expression
 */
static mx_handle_t new_event(void) {
    mx_handle_t h = 0;
    mx_status_t st = mx_event_create(0, &h);
    return st == MX_OK ? h : st;
}

static mx_handle_t new_timer(uint32_t options) {
    mx_handle_t h = 0;
    mx_status_t st = mx_timer_create(options, &h);
    return st == MX_OK ? h : st;
}

static mx_handle_t new_vmo(uint64_t size, uint32_t options) {
    mx_handle_t h = 0;
    mx_status_t st = mx_vmo_create(size, options, &h);
    return st == MX_OK ? h : st;
}

static mx_status_t new_channel(uint32_t options, mx_handle_t *c) {
    return mx_channel_create(options, &c[0], &c[1]);
}

static mx_handle_t dup_h(mx_handle_t h, mx_rights_t rights) {
    mx_handle_t d = 0;
    mx_status_t st = mx_handle_duplicate(h, rights, &d);
    return st == MX_OK ? d : st;
}

static mx_handle_t replace_h(mx_handle_t h, mx_rights_t rights) {
    mx_handle_t d = 0;
    mx_status_t st = mx_handle_replace(h, rights, &d);
    return st == MX_OK ? d : st;
}

static int64_t ack(mx_handle_t t) {
    uint64_t n = 0;
    mx_status_t st = mx_timer_ack(t, &n);
    return st == MX_OK ? (int64_t) n : st;
}

static int64_t vmo_rd(mx_handle_t h, void *buf, uint64_t off, uint64_t len) {
    uint64_t n = 0;
    mx_status_t st = mx_vmo_read(h, buf, off, len, &n);
    return st == MX_OK ? (int64_t) n : st;
}

static int64_t vmo_wr(mx_handle_t h, const void *buf, uint64_t off, uint64_t len) {
    uint64_t n = 0;
    mx_status_t st = mx_vmo_write(h, buf, off, len, &n);
    return st == MX_OK ? (int64_t) n : st;
}

// mx_vmo_map: the address, NULL on error (its status in map_st)
static mx_status_t map_st;

static char *map(mx_handle_t h, uint64_t len, uint32_t options, uint64_t off) {
    void *addr = NULL;
    map_st = mx_vmo_map(h, NULL, off, len, options, &addr);
    return map_st == MX_OK ? addr : NULL;
}

#define RW (MX_VM_PERM_READ | MX_VM_PERM_WRITE)

static uint32_t signals_of(int h) {
    mx_object_info_t in;
    return mx_object_get_info(h, &in) == 0 ? in.signals : 0xFFFFFFFF;
}

static int handles_of(int h) {
    mx_object_info_t in;
    return mx_object_get_info(h, &in) == 0 ? (int) in.handle_count : -1;
}

static uint64_t koid_of(int h) {
    mx_object_info_t in;
    return mx_object_get_info(h, &in) == 0 ? in.koid : 0;
}

/* ------------------------------------------------------------------------- */
/* Timer                                                                     */
/* ------------------------------------------------------------------------- */

static void test_timer() {
    mx_object_info_t in;
    uint32_t obs = 0;
    int t = new_timer(0);
    check("timer: create", t > 2048 && mx_object_get_info(t, &in) == 0 && in.type == MX_OBJ_TYPE_TIMER &&
          in.rights == MX_RIGHTS_TIMER && in.signals == 0);
    check("timer: create(bad flags) INVALID_ARGS", new_timer(5) == MX_ERR_INVALID_ARGS);
    check("timer: ack before it fired gives 0", ack(t) == 0);

    int64_t t0 = mono_ns();
    int r = mx_timer_set(t, 30000000LL, 0, MX_TIMER_RELATIVE);
    int w = mx_object_wait_one(t, MX_SIGNAL_SIGNALED, 2000000000LL, &obs);
    int64_t dt = mono_ns() - t0;
    check("timer: one shot of 30 ms fires (SIGNALED) after 30 ms",
          r == 0 && w == 0 && (obs & MX_SIGNAL_SIGNALED) && dt >= 29000000LL && dt < 1000000000LL);
    check("timer: ack gives 1 and clears SIGNALED",
          ack(t) == 1 && signals_of(t) == 0 && ack(t) == 0);
    sleep_ms(40);
    check("timer: a one shot timer fires once", signals_of(t) == 0 && ack(t) == 0);

    // An absolute deadline already past fires at once
    r = mx_timer_set(t, mono_ns() - 1000000, 0, 0);
    check("timer: absolute deadline in the past fires at once",
          r == 0 && mx_object_wait_one(t, MX_SIGNAL_SIGNALED, 1000000000LL, &obs) == 0 && ack(t) == 1);

    // Periodic: 10 ms for ~65 ms
    t0 = mono_ns();
    r = mx_timer_set(t, 10000000LL, 10000000LL, MX_TIMER_RELATIVE);
    sleep_ms(65);
    int64_t n = ack(t);
    check("timer: periodic 10 ms, ~6 firings in 65 ms counted by one ack", r == 0 && n >= 4 && n <= 8);
    w = mx_object_wait_one(t, MX_SIGNAL_SIGNALED, 1000000000LL, &obs);
    check("timer: periodic fires again after the ack", w == 0 && ack(t) >= 1);
    check("timer: cancel clears SIGNALED and stops it",
          mx_timer_cancel(t) == 0 && signals_of(t) == 0);
    sleep_ms(30);
    check("timer: nothing after cancel", signals_of(t) == 0 && ack(t) == 0);

    // Setting it again replaces the old deadline
    t0 = mono_ns();
    mx_timer_set(t, 5000000000LL, 0, MX_TIMER_RELATIVE);
    mx_timer_set(t, 10000000LL, 0, MX_TIMER_RELATIVE);
    w = mx_object_wait_one(t, MX_SIGNAL_SIGNALED, 2000000000LL, &obs);
    dt = mono_ns() - t0;
    check("timer: set again replaces the deadline", w == 0 && dt < 1000000000LL && ack(t) == 1);

    check("timer: period under 100 us INVALID_ARGS",
          mx_timer_set(t, 0, 1000, MX_TIMER_RELATIVE) == MX_ERR_INVALID_ARGS);
    check("timer: negative deadline / bad flags INVALID_ARGS",
          mx_timer_set(t, -5, 0, 0) == MX_ERR_INVALID_ARGS && mx_timer_set(t, 0, 0, 8) == MX_ERR_INVALID_ARGS);
    int ro = dup_h(t, MX_RIGHT_READ | MX_RIGHT_WAIT);
    check("timer: set and cancel need WRITE",
          ro > 0 && mx_timer_set(ro, 0, 0, 0) == MX_ERR_ACCESS_DENIED && mx_timer_cancel(ro) == MX_ERR_ACCESS_DENIED);
    int ev = new_event();
    check("timer calls on an event INVALID_ARGS", mx_timer_set(ev, 0, 0, 0) == MX_ERR_INVALID_ARGS);
    mx_handle_close(ev);
    mx_handle_close(ro);

    // Waiting on two timers: the earlier one wakes the waiter
    int t2 = new_timer(0);
    mx_timer_set(t, 200000000LL, 0, MX_TIMER_RELATIVE);
    mx_timer_set(t2, 20000000LL, 0, MX_TIMER_RELATIVE);
    mx_wait_item_t items[2] = { { t, MX_SIGNAL_SIGNALED, 0, 0 }, { t2, MX_SIGNAL_SIGNALED, 0, 0 } };
    t0 = mono_ns();
    r = mx_object_wait_many(items, 2, 2000000000LL);
    dt = mono_ns() - t0;
    check("timer: wait_many on two timers returns with the earlier one",
          r == MX_OK && items[1].pending == MX_SIGNAL_SIGNALED && items[0].pending == 0 && dt < 150000000LL);

    // Closing armed timers (one periodic) frees them: nothing fires into the void
    mx_timer_set(t2, 1000000LL, 1000000LL, MX_TIMER_RELATIVE);
    check("timer: closing armed timers", mx_handle_close(t) == 0 && mx_handle_close(t2) == 0);
    sleep_ms(5);
    int many[32], ok = 1;
    for(int i = 0; i < 32; i++) {
        many[i] = new_timer(0);
        ok = ok && many[i] > 0 && mx_timer_set(many[i], (32 - i) * 1000000LL, 0, MX_TIMER_RELATIVE) == 0;
    }
    for(int i = 0; i < 32 && ok; i++)
        ok = mx_object_wait_one(many[i], MX_SIGNAL_SIGNALED, 2000000000LL, NULL) == 0;
    for(int i = 0; i < 32; i++)
        mx_handle_close(many[i]);
    check("timer: 32 timers armed out of order all fire", ok);
}

/* ------------------------------------------------------------------------- */
/* Channel                                                                   */
/* ------------------------------------------------------------------------- */

static int ch_read(int h, void *buf, uint32_t nb, int32_t *hs, uint32_t nh, uint32_t *ab, uint32_t *ah) {
    return mx_channel_read(h, buf, nb, hs, nh, ab, ah);
}

static void *delayed_writer(void *arg) {
    int h = (int) (long) arg;
    sleep_ms(20);
    mx_channel_write(h, "late", 4, NULL, 0);
    return NULL;
}

static void test_channel() {
    int c[2] = {0, 0};
    mx_object_info_t in;
    char buf[256];
    int32_t hs[8];
    uint32_t ab = 0, ah = 0;

    check("channel: create", new_channel(0, c) == 0 && c[0] > 2048 && c[1] > 2048 && c[0] != c[1]);
    check("channel: ends are channels with the default rights and WRITABLE",
          mx_object_get_info(c[0], &in) == 0 && in.type == MX_OBJ_TYPE_CHANNEL && in.rights == MX_RIGHTS_CHANNEL &&
          in.signals == MX_SIGNAL_WRITABLE && signals_of(c[1]) == MX_SIGNAL_WRITABLE);
    mx_handle_t one = 0;
    check("channel: create(bad flags) INVALID_ARGS, no place for an end INVALID_ARGS",
          new_channel(1, c) == MX_ERR_INVALID_ARGS && mx_channel_create(0, &one, NULL) == MX_ERR_INVALID_ARGS);
    check("channel: read of an empty channel SHOULD_WAIT",
          ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == MX_ERR_SHOULD_WAIT);

    check("channel: write", mx_channel_write(c[0], "hello", 5, NULL, 0) == 0);
    check("channel: the other end becomes READABLE", signals_of(c[1]) == (MX_SIGNAL_READABLE | MX_SIGNAL_WRITABLE));
    check("channel: read with a small buffer BUFFER_TOO_SMALL and the size",
          ch_read(c[1], buf, 3, hs, 8, &ab, &ah) == MX_ERR_BUFFER_TOO_SMALL && ab == 5 && ah == 0);
    memset(buf, 0, sizeof(buf));
    check("channel: read gets the message whole",
          ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 5 && ah == 0 && memcmp(buf, "hello", 5) == 0);
    check("channel: not READABLE once read", signals_of(c[1]) == MX_SIGNAL_WRITABLE);

    // Order and both directions, empty messages too
    mx_channel_write(c[0], "1", 1, NULL, 0);
    mx_channel_write(c[0], "", 0, NULL, 0);
    mx_channel_write(c[0], "333", 3, NULL, 0);
    mx_channel_write(c[1], "back", 4, NULL, 0);
    int ok = ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 1 && buf[0] == '1';
    ok = ok && ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 0;
    ok = ok && ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 3 && memcmp(buf, "333", 3) == 0;
    ok = ok && ch_read(c[0], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 4 && memcmp(buf, "back", 4) == 0;
    check("channel: messages in order, both ways, empty ones too", ok);
    check("channel: rights: no DUPLICATE on a channel end", dup_h(c[0], MX_RIGHT_SAME_RIGHTS) == MX_ERR_ACCESS_DENIED);
    check("channel: too big a message BUFFER_TOO_SMALL",
          mx_channel_write(c[0], buf, MX_CHANNEL_MAX_BYTES + 1, NULL, 0) == MX_ERR_BUFFER_TOO_SMALL);
    check("channel: bad bytes pointer BAD_ADDRESS",
          mx_channel_write(c[0], (void *) 0x10, 4, NULL, 0) == MX_ERR_BAD_ADDRESS);

    // A blocked reader is woken by a write from another thread
    pthread_t th;
    pthread_create(&th, NULL, delayed_writer, (void *) (long) c[0]);
    uint32_t obs = 0;
    int w = mx_object_wait_one(c[1], MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 2000000000LL, &obs);
    pthread_join(th, NULL);
    check("channel: wait_one READABLE woken by a write of another thread",
          w == 0 && (obs & MX_SIGNAL_READABLE) && ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 &&
          ab == 4 && memcmp(buf, "late", 4) == 0);

    // Moving a handle
    int ev = new_event();
    uint64_t koid = koid_of(ev);
    int32_t send = ev;
    check("channel: write with an event handle", mx_channel_write(c[0], "ev", 2, &send, 1) == 0);
    check("channel: the writer's handle is gone", mx_object_get_info(ev, &in) == MX_ERR_BAD_HANDLE);
    hs[0] = 0;
    check("channel: read with no room for its handle BUFFER_TOO_SMALL",
          ch_read(c[1], buf, sizeof(buf), hs, 0, &ab, &ah) == MX_ERR_BUFFER_TOO_SMALL && ab == 2 && ah == 1);
    check("channel: read gets the handle", ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 &&
          ab == 2 && ah == 1 && hs[0] > 2048);
    int ev2 = hs[0];
    check("channel: the received handle is the same event with the same rights",
          koid_of(ev2) == koid && mx_object_get_info(ev2, &in) == 0 && in.rights == MX_RIGHTS_EVENT && in.handle_count == 1 &&
          mx_object_signal(ev2, 0, MX_SIGNAL_SIGNALED) == 0 && signals_of(ev2) == MX_SIGNAL_SIGNALED);

    // Failed writes keep the handles as they were
    int noxfer = dup_h(ev2, MX_RIGHT_WAIT | MX_RIGHT_DUPLICATE);
    send = noxfer;
    check("channel: a handle without TRANSFER ACCESS_DENIED, still there",
          mx_channel_write(c[0], "x", 1, &send, 1) == MX_ERR_ACCESS_DENIED && mx_object_get_info(noxfer, &in) == 0);
    int32_t two[2] = { ev2, ev2 };
    check("channel: the same handle twice INVALID_ARGS",
          mx_channel_write(c[0], "x", 1, two, 2) == MX_ERR_INVALID_ARGS && mx_object_get_info(ev2, &in) == 0);
    send = c[0];
    check("channel: an end through itself INVALID_ARGS",
          mx_channel_write(c[0], "x", 1, &send, 1) == MX_ERR_INVALID_ARGS && mx_object_get_info(c[0], &in) == 0);
    send = c[1];
    check("channel: the peer through the channel INVALID_ARGS",
          mx_channel_write(c[0], "x", 1, &send, 1) == MX_ERR_INVALID_ARGS && mx_object_get_info(c[1], &in) == 0);
    int32_t mixed[2] = { ev2, 12345 };
    check("channel: a bad handle in the list BAD_HANDLE, the good one stays",
          mx_channel_write(c[0], "x", 1, mixed, 2) == MX_ERR_BAD_HANDLE && mx_object_get_info(ev2, &in) == 0 &&
          signals_of(c[1]) == MX_SIGNAL_WRITABLE);
    mx_handle_close(noxfer);

    // In flight a handle still counts; a closed reader closes it
    int keep = dup_h(ev2, MX_RIGHT_SAME_RIGHTS);
    send = ev2;
    mx_channel_write(c[0], "", 0, &send, 1);
    check("channel: a handle in flight still counts", handles_of(keep) == 2);

    // Queue full
    int c2[2];
    new_channel(0, c2);
    ok = 1;
    for(int i = 0; i < (int) MX_CHANNEL_MAX_QUEUE && ok; i++)
        ok = mx_channel_write(c2[0], &i, sizeof(i), NULL, 0) == 0;
    check("channel: queue of 256 messages fills", ok);
    check("channel: then SHOULD_WAIT and the writer is not WRITABLE",
          mx_channel_write(c2[0], "x", 1, NULL, 0) == MX_ERR_SHOULD_WAIT && !(signals_of(c2[0]) & MX_SIGNAL_WRITABLE));
    int first = -1;
    ch_read(c2[1], &first, sizeof(first), NULL, 0, &ab, &ah);
    check("channel: one read makes it WRITABLE again", first == 0 && (signals_of(c2[0]) & MX_SIGNAL_WRITABLE));

    // Peer closed: queued messages stay readable, then EPIPE
    mx_channel_write(c2[1], "bye", 3, NULL, 0);
    check("channel: closing an end with a full queue", mx_handle_close(c2[1]) == 0);
    check("channel: PEER_CLOSED, not WRITABLE", signals_of(c2[0]) == (MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED));
    check("channel: write to a closed peer PEER_CLOSED", mx_channel_write(c2[0], "x", 1, NULL, 0) == MX_ERR_PEER_CLOSED);
    check("channel: what was queued is still read",
          ch_read(c2[0], buf, sizeof(buf), NULL, 0, &ab, &ah) == 0 && ab == 3 && memcmp(buf, "bye", 3) == 0);
    check("channel: then PEER_CLOSED", ch_read(c2[0], buf, sizeof(buf), NULL, 0, &ab, &ah) == MX_ERR_PEER_CLOSED &&
          signals_of(c2[0]) == MX_SIGNAL_PEER_CLOSED);
    mx_handle_close(c2[0]);

    // An end sent through another channel is not closed while in flight
    int x[2];
    new_channel(0, x);
    send = x[1];
    ok = mx_channel_write(c[0], "end", 3, &send, 1) == 0 && signals_of(x[0]) == MX_SIGNAL_WRITABLE;
    check("channel: an end in flight: its peer sees no PEER_CLOSED", ok);
    // c[1] has: the message with ev2, then this one
    ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah);
    int got_ev = ah == 1 ? hs[0] : 0;
    ok = ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ah == 1;
    int y = ok ? hs[0] : 0;
    ok = ok && mx_channel_write(x[0], "via", 3, NULL, 0) == 0 &&
         ch_read(y, buf, sizeof(buf), NULL, 0, &ab, &ah) == 0 && ab == 3 && memcmp(buf, "via", 3) == 0;
    check("channel: an end received through a channel works", ok);
    check("channel: closing it gives PEER_CLOSED", mx_handle_close(y) == 0 && (signals_of(x[0]) & MX_SIGNAL_PEER_CLOSED));
    mx_handle_close(x[0]);
    mx_handle_close(got_ev);

    // Closing the reader closes the handles queued for it
    send = got_ev = dup_h(keep, MX_RIGHT_SAME_RIGHTS);
    mx_channel_write(c[0], "", 0, &send, 1);
    int before = handles_of(keep);
    mx_handle_close(c[1]);
    check("channel: closing an end closes the handles in its queue", before == 2 && handles_of(keep) == 1);
    mx_handle_close(c[0]);
    mx_handle_close(keep);
}

/*
 * Cycles: an end queued (directly or through other channels) at an end it
 * holds could never be read again; such writes are refused
 */
static void test_channel_cycles() {
    int a[2], b[2], c[2], d[2], ev;
    char buf[16];
    int32_t hs[4];
    uint32_t ab, ah;
    new_channel(0, a);
    new_channel(0, b);
    new_channel(0, c);
    int32_t send = a[0];
    // a[0] waits at b[1]
    int ok = mx_channel_write(b[0], "a0", 2, &send, 1) == 0;
    check("channel cycle: an end through another channel", ok);
    // b[1] at a[0] would close the loop a[0] -> b[1] -> a[0]
    send = b[1];
    check("channel cycle: two ends in each other's queue INVALID_ARGS, the end stays",
          mx_channel_write(a[1], "b1", 2, &send, 1) == MX_ERR_INVALID_ARGS && handles_of(b[1]) == 1);
    // Three channels: b[1] at c[1] is fine, then c[1] at a[0] would loop
    send = b[1];
    ok = mx_channel_write(c[0], "b1", 2, &send, 1) == 0;
    send = c[1];
    check("channel cycle: three channels INVALID_ARGS",
          ok && mx_channel_write(a[1], "c1", 2, &send, 1) == MX_ERR_INVALID_ARGS && handles_of(c[1]) == 1);
    // c[1] holds b[1], which holds a[0]: an unrelated end may still go to a[0]
    new_channel(0, d);
    send = d[0];
    check("channel cycle: an unrelated end into the same queue is fine",
          mx_channel_write(a[1], "d0", 2, &send, 1) == 0);
    // An event in the message changes nothing: the check is per channel end
    ev = new_event();
    int32_t two[2] = { ev, c[1] };
    check("channel cycle: refused with an event beside it, both stay",
          mx_channel_write(a[1], "x", 1, two, 2) == MX_ERR_INVALID_ARGS &&
          handles_of(ev) == 1 && handles_of(c[1]) == 1);
    mx_handle_close(ev);
    // Read back down the chain: c[1] gives b[1], b[1] gives a[0], a[0] gives d[0]
    ok = ch_read(c[1], buf, sizeof(buf), hs, 4, &ab, &ah) == 0 && ah == 1;
    int b1 = ok ? hs[0] : 0;
    ok = ok && ch_read(b1, buf, sizeof(buf), hs, 4, &ab, &ah) == 0 && ah == 1;
    int a0 = ok ? hs[0] : 0;
    ok = ok && ch_read(a0, buf, sizeof(buf), hs, 4, &ab, &ah) == 0 && ah == 1;
    int d0 = ok ? hs[0] : 0;
    check("channel cycle: the chain reads back", ok && ab == 2 && memcmp(buf, "d0", 2) == 0);
    // Out of the queues the loop is no loop: a[0] at b[1] again is fine
    send = a0;
    check("channel cycle: after reading, the same ends move again",
          mx_channel_write(b[0], "a0", 2, &send, 1) == 0);
    // A read that fails late puts the message with its end back
    ok = mx_channel_read(b1, (void *) 1, sizeof(buf), hs, 4, &ab, &ah) == MX_ERR_BAD_ADDRESS &&
         (signals_of(b1) & MX_SIGNAL_READABLE);
    ok = ok && ch_read(b1, buf, sizeof(buf), hs, 4, &ab, &ah) == 0 && ah == 1;
    a0 = ok ? hs[0] : 0;
    check("channel cycle: a failed read keeps the end in the queue", ok);
    // Closing the holder closes what it holds: no leak without a loop
    send = a0;
    mx_channel_write(b[0], "a0", 2, &send, 1);
    mx_handle_close(b1);
    check("channel cycle: closing the holder closes the end in its queue",
          (signals_of(a[1]) & MX_SIGNAL_PEER_CLOSED) && (signals_of(b[0]) & MX_SIGNAL_PEER_CLOSED));
    mx_handle_close(a[1]);
    mx_handle_close(b[0]);
    mx_handle_close(c[0]);
    mx_handle_close(c[1]);
    mx_handle_close(d0);
    mx_handle_close(d[1]);
}

/*
 * Two threads at once: one queues a0 at b1, the other b1 at a0. Each write
 * alone is fine, both make a loop: exactly one must win, every round
 */
typedef struct {
    pthread_barrier_t bar;
    int via, end;               // write end into via
    int result;
} cross_t;

static void *cross_thread(void *arg) {
    cross_t *x = arg;
    int32_t send = x->end;
    pthread_barrier_wait(&x->bar);
    x->result = mx_channel_write(x->via, "x", 1, &send, 1);
    return NULL;
}

static void test_channel_cycle_race() {
    int a[2], b[2];
    new_channel(0, a);
    new_channel(0, b);
    char buf[4];
    int32_t hs[2];
    uint32_t ab, ah;
    int rounds = 0, ok = 1;
    for(; rounds < 200 && ok; rounds++) {
        cross_t x;
        pthread_barrier_init(&x.bar, NULL, 2);
        x.via = b[0];               // a0 -> the queue of b1
        x.end = a[0];
        x.result = 1;
        pthread_t t;
        pthread_create(&t, NULL, cross_thread, &x);
        int32_t send = b[1];        // b1 -> the queue of a0, at the same moment
        pthread_barrier_wait(&x.bar);
        int mine = mx_channel_write(a[1], "x", 1, &send, 1);
        pthread_join(t, NULL);
        pthread_barrier_destroy(&x.bar);
        if((x.result == 0) + (mine == 0) != 1) {
            ok = 0;
            break;
        }
        // Take the queued end back
        if(x.result == 0) {
            ok = ch_read(b[1], buf, sizeof(buf), hs, 2, &ab, &ah) == 0 && ah == 1;
            a[0] = hs[0];
        } else {
            ok = ch_read(a[0], buf, sizeof(buf), hs, 2, &ab, &ah) == 0 && ah == 1;
            b[1] = hs[0];
        }
    }
    check("channel cycle: two threads closing a loop at once: exactly one wins (200 rounds)",
          ok && rounds == 200);
    mx_handle_close(a[0]);
    mx_handle_close(a[1]);
    mx_handle_close(b[0]);
    mx_handle_close(b[1]);
}

/* ------------------------------------------------------------------------- */
/* Closing a handle another thread waits on                                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    int h[2];
    int n;                      // 1: mx_object_wait_one on h[0], 2: mx_object_wait_many on both
    int64_t timeout;
    volatile int started;
    int result;                 // the status
    uint32_t pending[2];
} waiter_t;

static void *waiter_thread(void *arg) {
    waiter_t *w = arg;
    w->started = 1;
    if(w->n == 1) {
        w->result = mx_object_wait_one(w->h[0], MX_SIGNAL_SIGNALED | MX_SIGNAL_READABLE, w->timeout, &w->pending[0]);
    } else {
        mx_wait_item_t it[2] = {
            { w->h[0], MX_SIGNAL_SIGNALED, 0, 0 },
            { w->h[1], MX_SIGNAL_SIGNALED, 0, 0 },
        };
        w->result = mx_object_wait_many(it, 2, w->timeout);
        w->pending[0] = it[0].pending;
        w->pending[1] = it[1].pending;
    }
    return NULL;
}

// Sets up a waiter (start_waiter runs it)
static void run_waiter(waiter_t *w, int n, int h0, int h1, int64_t timeout) {
    memset(w, 0, sizeof(*w));
    w->h[0] = h0;
    w->h[1] = h1;
    w->n = n;
    w->timeout = timeout;
    w->result = 12345;
}

static pthread_t start_waiter(waiter_t *w) {
    pthread_t t;
    pthread_create(&t, NULL, waiter_thread, w);
    while(!w->started)
        sleep_ms(1);
    sleep_ms(30);               // in the kernel, asleep
    return t;
}

static void test_wait_cancel() {
    waiter_t w;
    pthread_t t;

    // mx_object_wait_one: closing its handle ends the wait at once
    int ev = new_event();
    run_waiter(&w, 1, ev, 0, MX_TIME_INFINITE);
    t = start_waiter(&w);
    int still = w.result == 12345;
    int64_t t0 = mono_ns();
    mx_handle_close(ev);
    pthread_join(t, NULL);
    check("wait cancel: wait_one ends with CANCELED when another thread closes the handle",
          still && w.result == MX_ERR_CANCELED && (w.pending[0] & MX_SIGNAL_HANDLE_CLOSED) &&
          mono_ns() - t0 < 1000000000LL);

    // mx_object_wait_many: the closed one is marked, the other not
    int e1 = new_event(), e2 = new_event();
    run_waiter(&w, 2, e1, e2, MX_TIME_INFINITE);
    t = start_waiter(&w);
    mx_handle_close(e2);
    pthread_join(t, NULL);
    check("wait cancel: wait_many CANCELED, HANDLE_CLOSED only on the closed item",
          w.result == MX_ERR_CANCELED && (w.pending[1] & MX_SIGNAL_HANDLE_CLOSED) &&
          !(w.pending[0] & MX_SIGNAL_HANDLE_CLOSED));
    mx_handle_close(e1);

    // Another handle to the same object: the wait goes on
    ev = new_event();
    int dup = dup_h(ev, MX_RIGHT_SAME_RIGHTS);
    run_waiter(&w, 1, dup, 0, MX_TIME_INFINITE);
    t = start_waiter(&w);
    mx_handle_close(ev);
    sleep_ms(30);
    still = w.result == 12345;
    mx_object_signal(dup, 0, MX_SIGNAL_SIGNALED);
    pthread_join(t, NULL);
    check("wait cancel: closing another handle to the object doesn't end the wait",
          still && w.result == 0 && (w.pending[0] & MX_SIGNAL_SIGNALED) && !(w.pending[0] & MX_SIGNAL_HANDLE_CLOSED));
    mx_handle_close(dup);

    // mx_handle_replace closes the old value
    ev = new_event();
    run_waiter(&w, 1, ev, 0, MX_TIME_INFINITE);
    t = start_waiter(&w);
    int nev = replace_h(ev, MX_RIGHT_SAME_RIGHTS);
    pthread_join(t, NULL);
    check("wait cancel: handle_replace ends the wait on the old value",
          nev > 0 && w.result == MX_ERR_CANCELED);
    mx_handle_close(nev);

    // Sending it through a channel moves it out of the table
    int c[2];
    new_channel(0, c);
    ev = new_event();
    run_waiter(&w, 1, ev, 0, MX_TIME_INFINITE);
    t = start_waiter(&w);
    int32_t send = ev;
    int wr = mx_channel_write(c[0], "e", 1, &send, 1);
    pthread_join(t, NULL);
    check("wait cancel: a handle sent through a channel ends the wait on it",
          wr == 0 && w.result == MX_ERR_CANCELED);

    // A channel end closed while a thread waits for a message on it
    // c[1] has the message with the event (READABLE): empty it first
    char buf[4];
    int32_t hs[2];
    uint32_t ab, ah;
    ch_read(c[1], buf, sizeof(buf), hs, 2, &ab, &ah);
    mx_handle_close(hs[0]);
    run_waiter(&w, 1, c[1], 0, MX_TIME_INFINITE);
    t = start_waiter(&w);
    mx_handle_close(c[1]);
    pthread_join(t, NULL);
    check("wait cancel: closing a channel end someone reads ends the wait",
          w.result == MX_ERR_CANCELED && (w.pending[0] & MX_SIGNAL_HANDLE_CLOSED));
    mx_handle_close(c[0]);

    // A timed wait on a closed handle: ECANCELED, not ETIMEDOUT
    ev = new_event();
    run_waiter(&w, 1, ev, 0, 5000000000LL);
    t = start_waiter(&w);
    t0 = mono_ns();
    mx_handle_close(ev);
    pthread_join(t, NULL);
    check("wait cancel: a timed wait ends early with CANCELED",
          w.result == MX_ERR_CANCELED && mono_ns() - t0 < 2000000000LL);

    // Many rounds of close right as the wait starts: always ends (the close
    // before the waiter is listed must not be missed)
    int ok = 1;
    for(int i = 0; i < 100 && ok; i++) {
        ev = new_event();
        run_waiter(&w, 1, ev, 0, 2000000000LL);
        pthread_create(&t, NULL, waiter_thread, &w);
        if(i & 1)
            sched_yield();
        mx_handle_close(ev);
        pthread_join(t, NULL);
        ok = w.result == MX_ERR_CANCELED || w.result == MX_ERR_BAD_HANDLE;
    }
    check("wait cancel: close racing with the start of the wait (100 rounds): BAD_HANDLE or CANCELED, no timeout", ok);
}

/* ------------------------------------------------------------------------- */
/* Memory object                                                             */
/* ------------------------------------------------------------------------- */

static void test_vmo() {
    mx_object_info_t in;
    uint64_t size = 0;
    char buf[64];
    int v = new_vmo(10000, 0);
    check("vmo: create", v > 2048 && mx_object_get_info(v, &in) == 0 && in.type == MX_OBJ_TYPE_VMO && in.rights == MX_RIGHTS_VMO &&
          mx_vmo_get_size(v, &size) == 0 && size == 10000);
    check("vmo: too big OUT_OF_RANGE, bad flags INVALID_ARGS",
          new_vmo(MX_VMO_MAX_SIZE + 1, 0) == MX_ERR_OUT_OF_RANGE && new_vmo(4096, 1) == MX_ERR_INVALID_ARGS);
    memset(buf, 'x', sizeof(buf));
    check("vmo: new memory reads as zeros", vmo_rd(v, buf, 5000, 64) == 64 && buf[0] == 0 && buf[63] == 0);
    check("vmo: write across a page boundary", vmo_wr(v, "abcdef", 4093, 6) == 6);
    memset(buf, 0, sizeof(buf));
    check("vmo: read it back", vmo_rd(v, buf, 4093, 6) == 6 && memcmp(buf, "abcdef", 6) == 0);
    check("vmo: read at the end is short, after it 0",
          vmo_rd(v, buf, 9990, 64) == 10 && vmo_rd(v, buf, 20000, 8) == 0);
    check("vmo: write at the end is short, after it OUT_OF_RANGE",
          vmo_wr(v, "0123456789AB", 9995, 12) == 5 && vmo_wr(v, "x", 10000, 1) == MX_ERR_OUT_OF_RANGE);
    check("vmo: bad buffer BAD_ADDRESS", vmo_rd(v, (void *) 0x10, 0, 8) == MX_ERR_BAD_ADDRESS);

    // Mapping: the size rounded up to pages (3)
    char *m = map(v, 3 * 4096, RW, 0);
    check("vmo: map", m != NULL);
    if(m == NULL)
        return;
    check("vmo: the mapping shows what was written", memcmp(m + 4093, "abcdef", 6) == 0);
    strcpy(m + 8192, "through the mapping");
    memset(buf, 0, sizeof(buf));
    check("vmo: a write to the mapping is in the object",
          vmo_rd(v, buf, 8192, 20) == 20 && strcmp(buf, "through the mapping") == 0);
    char *m2 = map(v, 4096, MX_VM_PERM_READ, 8192);
    check("vmo: a second mapping at an offset sees the same pages",
          m2 != NULL && strcmp(m2, "through the mapping") == 0);
    m[8192] = 'T';
    check("vmo: ... at once", m2 != NULL && m2[0] == 'T');
    if(m2 != NULL)
        munmap(m2, 4096);
    check("vmo: map past the end / unaligned offset / bad flags INVALID_ARGS",
          map(v, 4 * 4096, MX_VM_PERM_READ, 0) == NULL && map_st == MX_ERR_INVALID_ARGS &&
          map(v, 4096, MX_VM_PERM_READ, 100) == NULL && map_st == MX_ERR_INVALID_ARGS &&
          map(v, 4096, MX_VM_PERM_READ | 0x100, 0) == NULL && map_st == MX_ERR_INVALID_ARGS);

    // Rights
    int ro = dup_h(v, MX_RIGHT_READ | MX_RIGHT_MAP);
    char *r = map(ro, 4096, MX_VM_PERM_READ, 4096);
    check("vmo: read only handle: PROT_WRITE ACCESS_DENIED, PROT_READ fine",
          map(ro, 4096, RW, 0) == NULL && map_st == MX_ERR_ACCESS_DENIED &&
          r != NULL && r[0] == 'd');
    check("vmo: ... and the mapping can't be made writable",
          r != NULL && mprotect(r, 4096, PROT_READ | PROT_WRITE) == -1 && errno == EACCES);
    check("vmo: read only handle can't write", vmo_wr(ro, "x", 0, 1) == MX_ERR_ACCESS_DENIED);
    int nomap = dup_h(v, MX_RIGHT_READ | MX_RIGHT_WRITE);
    check("vmo: no MAP right ACCESS_DENIED", map(nomap, 4096, MX_VM_PERM_READ, 0) == NULL && map_st == MX_ERR_ACCESS_DENIED);
    mx_handle_close(nomap);
    mx_handle_close(ro);
    if(r != NULL)
        munmap(r, 4096);

    // fork shares the mapping (not the handle)
    int pid = fork();
    if(pid == 0) {
        strcpy(m, "from the child");
        exit(mx_object_get_info(v, &in) == MX_ERR_BAD_HANDLE ? 0 : 1);
    }
    memset(buf, 0, sizeof(buf));
    check("vmo: fork: the child writes into the shared mapping, has no handle",
          wait_status(pid) == 0 && vmo_rd(v, buf, 0, 15) == 15 && strcmp(buf, "from the child") == 0);

    // Through a channel to another handle; the mapping outlives the handles
    int c[2];
    new_channel(0, c);
    int32_t send = dup_h(v, MX_RIGHT_SAME_RIGHTS);
    int32_t got = 0;
    uint32_t ab, ah;
    int ok = mx_channel_write(c[0], "vmo", 3, &send, 1) == 0 &&
             mx_channel_read(c[1], buf, sizeof(buf), &got, 1, &ab, &ah) == 0 && ah == 1;
    char *m3 = ok ? map(got, 4096, RW, 0) : NULL;
    check("vmo: sent through a channel and mapped: the same memory",
          m3 != NULL && strcmp(m3, "from the child") == 0);
    mx_handle_close(c[0]);
    mx_handle_close(c[1]);
    mx_handle_close(got);
    mx_handle_close(v);
    check("vmo: mappings keep the memory after the last handle closed",
          m3 != NULL && strcmp(m, "from the child") == 0 && (m3[1] = 'R', m[1] == 'R'));
    munmap(m, 3 * 4096);
    if(m3 != NULL)
        munmap(m3, 4096);

    // Big and lazy: 64 MB costs nothing until touched
    int big = new_vmo(64 << 20, 0);
    char *bm = big > 0 ? map(big, 64 << 20, RW, 0) : NULL;
    ok = bm != NULL;
    if(ok) {
        bm[(64 << 20) - 1] = 7;
        ok = vmo_rd(big, buf, (64 << 20) - 1, 1) == 1 && buf[0] == 7;
        munmap(bm, 64 << 20);
    }
    mx_handle_close(big);
    check("vmo: 64 MB object mapped whole, last byte shared", ok);
}

// A mapping written all the time while the main thread takes snapshots of it
typedef struct {
    volatile uint32_t *words;       // one per page, counted up together
    volatile int stop, lost;
} snap_writer_t;
#define SNAP_PAGES 16

static void *snap_writer(void *arg) {
    snap_writer_t *w = arg;
    for(uint32_t n = 1; !w->stop; n++) {
        for(int i = 0; i < SNAP_PAGES; i++) {
            if(w->words[i * 1024] != n - 1)
                w->lost++;
            w->words[i * 1024] = n;
        }
    }
    return NULL;
}

static mx_handle_t snapshot(mx_handle_t h, uint64_t off, uint64_t len) {
    mx_handle_t c = 0;
    mx_status_t st = mx_vmo_create_child(h, MX_VMO_CHILD_SNAPSHOT, off, len, &c);
    return st == MX_OK ? c : st;
}

static void test_vmo_snapshot() {
    char buf[16];
    uint64_t size = 0;
    int v = new_vmo(10000, 0);
    char *m = map(v, 3 * 4096, RW, 0), *m2 = map(v, 3 * 4096, MX_VM_PERM_READ, 0);
    if(m == NULL || m2 == NULL) {
        check("vmo snapshot: map", 0);
        return;
    }
    strcpy(m, "one");
    strcpy(m + 4096, "two");
    int c = snapshot(v, 0, 10000);
    char *cm = map(c, 3 * 4096, RW, 0);
    check("vmo snapshot: has the contents and the size", cm != NULL && strcmp(cm, "one") == 0 &&
          strcmp(cm + 4096, "two") == 0 && cm[8192] == 0 && mx_vmo_get_size(c, &size) == 0 && size == 10000);
    if(cm == NULL)
        return;
    m[0] = 'O';                     // through a mapping made before
    m[8192] = 'x';                  // a page that wasn't there yet
    check("vmo snapshot: writes to the original stay there, all its mappings see them",
          strcmp(cm, "one") == 0 && cm[8192] == 0 && strcmp(m2, "One") == 0 && m2[8192] == 'x');
    cm[4096] = 'T';
    check("vmo snapshot: writes to the copy too", strcmp(m + 4096, "two") == 0 && strcmp(cm + 4096, "Two") == 0);
    int cc = snapshot(c, 4096, 4096);
    vmo_wr(c, "2", 4096, 1);
    check("vmo snapshot: of a snapshot, from an offset, against mx_vmo_write",
          vmo_rd(cc, buf, 0, 16) == 16 && strcmp(buf, "Two") == 0 && strcmp(cm + 4096, "2wo") == 0);
    mx_handle_close(cc);

    int nodup = dup_h(v, MX_RIGHT_READ | MX_RIGHT_MAP);
    check("vmo snapshot: options, range and rights checked",
          mx_vmo_create_child(v, 0, 0, 4096, &cc) == MX_ERR_INVALID_ARGS &&
          snapshot(v, 100, 4096) == MX_ERR_INVALID_ARGS && snapshot(v, 0, 100) == MX_ERR_INVALID_ARGS &&
          snapshot(v, 4096, 10000) == MX_ERR_INVALID_ARGS && snapshot(nodup, 0, 4096) == MX_ERR_ACCESS_DENIED);
    mx_handle_close(nodup);

    // A futex word whose page is replaced while another process waits on it
    int *word = (int *) (m + 64);
    int pid = fork();
    if(pid == 0) {
        struct timespec ts = { 5, 0 };
        exit(syscall(SYS_futex, word, FUTEX_WAIT, 0, &ts, NULL, 0) == 0 ? 0 : 1);
    }
    sleep_ms(100);
    cc = snapshot(v, 0, 4096);
    *word = 1;
    int woke = (int) syscall(SYS_futex, word, FUTEX_WAKE, 1, NULL, NULL, 0);
    check("vmo snapshot: a shared futex still wakes its waiter", woke == 1 && wait_status(pid) == 0);
    mx_handle_close(cc);
    munmap(m, 3 * 4096);
    munmap(m2, 3 * 4096);
    munmap(cm, 3 * 4096);
    mx_handle_close(c);
    mx_handle_close(v);

    // Taken while another thread writes: never changes later, no write is lost
    v = new_vmo(SNAP_PAGES * 4096, 0);
    snap_writer_t w = { .words = (volatile uint32_t *) map(v, SNAP_PAGES * 4096, RW, 0) };
    pthread_t t;
    pthread_create(&t, NULL, snap_writer, &w);
    int same = 1;
    for(int i = 0; i < 200; i++) {
        uint32_t first[SNAP_PAGES], again;
        c = snapshot(v, 0, SNAP_PAGES * 4096);
        for(int j = 0; j < SNAP_PAGES; j++)
            same &= vmo_rd(c, &first[j], j * 4096, 4) == 4;
        if(i % 20 == 0)
            sleep_ms(2);
        for(int j = 0; j < SNAP_PAGES; j++)
            same &= vmo_rd(c, &again, j * 4096, 4) == 4 && again == first[j];
        mx_handle_close(c);
    }
    w.stop = 1;
    pthread_join(t, NULL);
    check("vmo snapshot: 200 taken under a writing thread stay as they were", same);
    check("vmo snapshot: ... and it loses no write", w.lost == 0);
    munmap((void *) w.words, SNAP_PAGES * 4096);
    mx_handle_close(v);
}


/* ------------------------------------------------------------------------- */
/* Surfaces and the VMO <-> fd bridge                                        */
/* ------------------------------------------------------------------------- */

static void test_surface() {
    const uint64_t size = 4096;
    int vmo = h_vmo_create(size, 0);
    void *map1 = vmo > 0 ? h_vmo_map(vmo, NULL, size, PROT_READ | PROT_WRITE, 0, 0) : MAP_FAILED;
    int fd = vmo > 0 ? fd_from_h(vmo, O_CLOEXEC) : -1;
    void *map_fd = fd >= 0 ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    int imported = fd >= 0 ? h_vmo_from_fd(fd) : -1;
    void *map2 = imported > 0 ? h_vmo_map(imported, NULL, size, PROT_READ | PROT_WRITE, 0, 0) : MAP_FAILED;

    int ok = vmo > 0 && map1 != MAP_FAILED && fd >= 0 && map_fd != MAP_FAILED &&
             imported > 0 && map2 != MAP_FAILED;
    if(ok) {
        ((uint32_t *) map1)[17] = 0xA1B2C3D4;
        ok = ((uint32_t *) map_fd)[17] == 0xA1B2C3D4 &&
             ((uint32_t *) map2)[17] == 0xA1B2C3D4;
    }
    check("surface: VMO handle, fd and imported VMO share the same pages", ok);

    mx_handle_t surface = MX_HANDLE_INVALID, small, back = MX_HANDLE_INVALID;
    mx_surface_info_t info;
    memset(&info, 0, sizeof(info));
    int info_ok = mx_surface_create(imported, 16, 16, 64, MX_SURFACE_FORMAT_XRGB8888, &surface) == MX_OK &&
                  mx_surface_get_info(surface, &info) == MX_OK &&
                  info.width == 16 && info.height == 16 && info.stride == 64 &&
                  info.format == MX_SURFACE_FORMAT_XRGB8888 && info.size == 1024;
    check("surface: its layout describes the VMO", info_ok);
    uint32_t pixel = 0;
    check("surface: gives its VMO back, not one too small for it",
          mx_surface_get_vmo(surface, MX_RIGHT_READ | MX_RIGHT_MAP, &back) == MX_OK &&
          mx_vmo_read(back, &pixel, 17 * 4, 4, NULL) == MX_OK && pixel == 0xA1B2C3D4 &&
          mx_surface_create(imported, 64, 64, 256, MX_SURFACE_FORMAT_XRGB8888, &small) != MX_OK);
    mx_handle_close(back);

    int channel[2] = { H_INVALID, H_INVALID };
    int duplicate = surface > 0 ? h_duplicate(surface, H_RIGHTS_SURFACE) : -1;
    int received = H_INVALID;
    uint32_t actual_bytes = 0, actual_handles = 0;
    char marker = 'S', returned = 0;
    int channel_ok = surface > 0 && h_channel_create(0, channel) == 0 && duplicate > 0 &&
                     h_channel_write(channel[0], &marker, sizeof(marker), &duplicate, 1) == 0 &&
                     h_channel_read(channel[1], &returned, sizeof(returned), &received, 1,
                                    &actual_bytes, &actual_handles) == 0;
    mx_object_info_t original_info, received_info;
    channel_ok = channel_ok && returned == marker && actual_bytes == sizeof(marker) &&
                 actual_handles == 1 && h_info(surface, &original_info) == 0 &&
                 h_info(received, &received_info) == 0 &&
                 original_info.type == H_TYPE_SURFACE && received_info.type == H_TYPE_SURFACE &&
                 original_info.koid == received_info.koid;
    check("surface: channel transfer preserves the original Surface capability and koid", channel_ok);

    if(received > 0) h_close(received);
    if(channel[0] > 0) h_close(channel[0]);
    if(channel[1] > 0) h_close(channel[1]);
    if(surface > 0) h_close(surface);
    if(map2 != MAP_FAILED) munmap(map2, size);
    if(map_fd != MAP_FAILED) munmap(map_fd, size);
    if(map1 != MAP_FAILED) munmap(map1, size);
    if(fd >= 0) close(fd);
    if(imported > 0) h_close(imported);
    if(vmo > 0) h_close(vmo);
}

/* ------------------------------------------------------------------------- */
/* libsys helpers: wait sets, channel call, status names                     */
/* ------------------------------------------------------------------------- */

static void test_libsys_helpers() {
    // Public output parameters are deterministic even when the syscall fails.
    mx_object_info_t bad_info;
    memset(&bad_info, 0xA5, sizeof(bad_info));
    mx_status_t bad = mx_object_get_info(MX_HANDLE_INVALID, &bad_info);
    mx_signals_t observed = 0xFFFFFFFFu;
    mx_status_t wait_bad = mx_object_wait_one(MX_HANDLE_INVALID, MX_SIGNAL_SIGNALED, 0, &observed);
    mx_wait_item_t bad_item = { MX_HANDLE_INVALID, MX_SIGNAL_SIGNALED, 0xFFFFFFFFu, 0 };
    mx_status_t many_bad = mx_object_wait_many(&bad_item, 1, 0);
    int bad_fd = 123;
    mx_status_t fd_bad = mx_handle_to_fd(MX_HANDLE_INVALID, 0, &bad_fd);
    int32_t bad_exit = 123;
    mx_status_t process_bad = mx_process_wait(MX_HANDLE_INVALID, 0, &bad_exit);
    uint32_t call_bytes = 77, call_handles = 88;
    mx_status_t call_bad = mx_channel_call(MX_HANDLE_INVALID, NULL, 0, &call_bytes, &call_handles);
    mx_handle_t bad_svc = 123;
    mx_status_t svc_bad = mx_svc_connect(MX_HANDLE_INVALID, NULL, &bad_svc);
    check("libsys outputs: neutral values on syscall failure",
          bad == MX_ERR_BAD_HANDLE && bad_info.type == MX_OBJ_TYPE_NONE &&
          bad_info.rights == MX_RIGHT_NONE && bad_info.koid == 0 &&
          bad_info.signals == MX_SIGNAL_NONE && bad_info.handle_count == 0 &&
          wait_bad == MX_ERR_BAD_HANDLE && observed == MX_SIGNAL_NONE &&
          many_bad == MX_ERR_BAD_HANDLE && bad_item.pending == MX_SIGNAL_NONE &&
          fd_bad == MX_ERR_BAD_HANDLE && bad_fd == -1 &&
          process_bad == MX_ERR_BAD_HANDLE && bad_exit == 0 &&
          call_bad == MX_ERR_INVALID_ARGS &&
          call_bytes == 0 && call_handles == 0 && svc_bad == MX_ERR_INVALID_ARGS &&
          bad_svc == MX_HANDLE_INVALID);
    static mx_waitset_t ws;
    mx_wait_result_t res[4];
    uint32_t n = 99;
    mx_handle_t ev[MX_WAIT_MANY_MAX + 1];
    mx_waitset_init(&ws);
    int ok = 1;
    for(uint32_t i = 0; i <= MX_WAIT_MANY_MAX; i++)
        ev[i] = new_event();
    for(uint32_t i = 0; i < MX_WAIT_MANY_MAX && ok; i++)
        ok = mx_waitset_add(&ws, ev[i], MX_SIGNAL_SIGNALED, 1000 + i) == MX_OK;
    check("libsys waitset: 64 entries, then NO_RESOURCES, a twice-added handle ALREADY_EXISTS",
          ok && mx_waitset_add(&ws, ev[MX_WAIT_MANY_MAX], MX_SIGNAL_SIGNALED, 0) == MX_ERR_NO_RESOURCES &&
          mx_waitset_add(&ws, ev[3], MX_SIGNAL_SIGNALED, 0) == MX_ERR_ALREADY_EXISTS);
    check("libsys waitset: nothing signaled: TIMED_OUT, no results",
          mx_waitset_wait(&ws, MX_MSEC(10), res, 4, &n) == MX_ERR_TIMED_OUT && n == 0);
    mx_object_signal(ev[5], 0, MX_SIGNAL_SIGNALED);
    mx_object_signal(ev[40], 0, MX_SIGNAL_SIGNALED);
    ok = mx_waitset_wait(&ws, MX_SEC(1), res, 4, &n) == MX_OK && n == 2 && res[0].handle == ev[5] &&
         res[0].cookie == 1005 && res[1].cookie == 1040 && res[1].pending == MX_SIGNAL_SIGNALED;
    check("libsys waitset: the signaled entries with their cookies, in order", ok);
    ok = mx_waitset_wait(&ws, MX_SEC(1), res, 1, &n) == MX_OK && n == 1 && res[0].cookie == 1005;
    check("libsys waitset: results cut at max", ok);
    ok = mx_waitset_remove(&ws, ev[5]) == MX_OK && mx_waitset_remove(&ws, ev[5]) == MX_ERR_NOT_FOUND &&
         mx_waitset_modify(&ws, ev[40], MX_SIGNAL_USER0) == MX_OK &&
         mx_waitset_wait(&ws, 0, res, 4, &n) == MX_ERR_TIMED_OUT &&
         mx_waitset_add(&ws, ev[MX_WAIT_MANY_MAX], MX_SIGNAL_SIGNALED, 7) == MX_OK &&
         mx_object_signal(ev[MX_WAIT_MANY_MAX], 0, MX_SIGNAL_SIGNALED) == MX_OK &&
         mx_waitset_wait(&ws, 0, res, 4, &n) == MX_OK && n == 1 && res[0].cookie == 7;
    check("libsys waitset: remove, modify, add after remove", ok);
    for(uint32_t i = 0; i <= MX_WAIT_MANY_MAX; i++)
        mx_handle_close(ev[i]);
    mx_waitset_init(&ws);
    int64_t t0 = mono_ns();
    check("libsys waitset: empty: sleeps the timeout, INVALID_ARGS without one",
          mx_waitset_wait(&ws, MX_MSEC(20), res, 4, &n) == MX_ERR_TIMED_OUT && mono_ns() - t0 >= 19000000LL &&
          mx_waitset_wait(&ws, MX_TIME_INFINITE, res, 4, &n) == MX_ERR_INVALID_ARGS);

    // Channel call: the reply is the next message at the caller's end
    mx_handle_t c[2] = { 0, 0 };
    char req[8] = { 0 }, rep[8] = { 0 };
    uint32_t ab = 0, ah = 0;
    new_channel(0, c);
    check("libsys channel: read_wait TIMED_OUT on an empty channel",
          mx_channel_read_wait(c[0], rep, sizeof(rep), NULL, 0, MX_MSEC(10), &ab, &ah) == MX_ERR_TIMED_OUT);
    mx_channel_write(c[1], "pong", 4, NULL, 0);
    mx_channel_call_args_t args = { "ping", NULL, 4, 0, rep, NULL, sizeof(rep), 0 };
    ok = mx_channel_call(c[0], &args, MX_SEC(1), &ab, &ah) == MX_OK && ab == 4 && memcmp(rep, "pong", 4) == 0 &&
         mx_channel_read(c[1], req, sizeof(req), NULL, 0, &ab, &ah) == MX_OK && memcmp(req, "ping", 4) == 0;
    check("libsys channel: call writes the request and reads the reply", ok);
    mx_handle_close(c[1]);
    check("libsys channel: call to a closed peer PEER_CLOSED",
          mx_channel_call(c[0], &args, MX_SEC(1), &ab, &ah) == MX_ERR_PEER_CLOSED);
    mx_handle_close(c[0]);

    check("libsys: status names, closing MX_HANDLE_INVALID is fine, a stale handle BAD_HANDLE",
          strcmp(mx_status_str(MX_ERR_TIMED_OUT), "MX_ERR_TIMED_OUT") == 0 &&
          strcmp(mx_status_str(-9999), "MX_ERR_UNKNOWN") == 0 && mx_handle_close(MX_HANDLE_INVALID) == MX_OK &&
          mx_handle_close(c[0]) == MX_ERR_BAD_HANDLE);
}

/*
 * init's service registry (system/core/init/init.c, libsys/svc.h): systest started
 * by init (make test) has a registry channel as startup handle 0
 */
static void test_registry() {
    mx_handle_t root = MX_HANDLE_INVALID;
    if(mx_svc_root(&root) != MX_OK) {
        check("registry: init (pid 1) gave its child a registry channel", getppid() != 1);
        printf("registry: no registry channel (not started by init), not checked\n");
        return;
    }
    mx_handle_t svc = 0, svc2 = 0, cl = 0, srv = 0, root2 = 0, h = 0;
    check("registry: connect to an unknown name NOT_FOUND",
          mx_svc_connect(root, "systest.none", &h) == MX_ERR_NOT_FOUND);
    check("registry: bad names refused",
          mx_svc_register(root, "", &h) == MX_ERR_INVALID_ARGS &&
          mx_svc_connect(root, "0123456789012345678901234567890123", &h) == MX_ERR_INVALID_ARGS);
    check("registry: register a name, a second register ALREADY_EXISTS",
          mx_svc_register(root, "systest.echo", &svc) == MX_OK &&
          mx_svc_register(root, "systest.echo", &svc2) == MX_ERR_ALREADY_EXISTS);
    check("registry: connect gives a channel, the service accepts its other end",
          mx_svc_connect(root, "systest.echo", &cl) == MX_OK &&
          mx_svc_accept(svc, MX_SEC(1), &srv) == MX_OK);
    char buf[8] = { 0 };
    uint32_t ab = 0, ah = 0;
    int ok = mx_channel_write(cl, "ping", 4, NULL, 0) == MX_OK &&
             mx_channel_read_wait(srv, buf, sizeof(buf), NULL, 0, MX_SEC(1), &ab, &ah) == MX_OK &&
             ab == 4 && memcmp(buf, "ping", 4) == 0;
    check("registry: client and service talk over the new channel", ok);
    mx_handle_close(cl);
    mx_handle_close(srv);
    check("registry: accept times out without clients",
          mx_svc_accept(svc, MX_MSEC(20), &srv) == MX_ERR_TIMED_OUT);
    ok = mx_svc_clone(root, &root2) == MX_OK && mx_svc_connect(root2, "systest.echo", &cl) == MX_OK &&
         mx_svc_accept(svc, MX_SEC(1), &srv) == MX_OK;
    check("registry: a cloned registry channel works the same", ok);
    mx_handle_close(cl);
    mx_handle_close(srv);
    mx_handle_close(root2);
    // The name goes with the service's channel
    mx_handle_close(svc);
    check("registry: a closed service's name is NOT_FOUND, then free again",
          mx_svc_connect(root, "systest.echo", &h) == MX_ERR_NOT_FOUND &&
          mx_svc_register(root, "systest.echo", &svc) == MX_OK);
    mx_handle_close(svc);
}

/* ------------------------------------------------------------------------- */
/* What the kernel tells about its objects (mx_object_query)                  */
/* ------------------------------------------------------------------------- */

static mx_handle_record_t recs[256];

static mx_status_t query_system(uint32_t topic, void *buf, uint64_t size, uint32_t *n) {
    mx_handle_t system;
    mx_status_t st = mx_system_open(&system);
    if(st != MX_OK)
        return st;
    st = mx_object_query(system, topic, buf, size, n, NULL);
    mx_handle_close(system);
    return st;
}

// pid 0: the caller
static mx_status_t query_process(int32_t pid, uint32_t topic, void *buf, uint64_t size, uint32_t *n) {
    mx_handle_t system, p = MX_HANDLE_INVALID;
    mx_status_t st = MX_OK;
    if(pid) {
        st = mx_system_open(&system);
        if(st != MX_OK)
            return st;
        st = mx_process_open(system, pid, &p);
        mx_handle_close(system);
        if(st != MX_OK)
            return st;
    }
    st = mx_object_query(p, topic, buf, size, n, NULL);
    mx_handle_close(p);
    return st;
}

// The rules of the call itself
static void test_query(void) {
    static mx_process_record_t procs[128];
    mx_handle_t system = MX_HANDLE_INVALID, ev = new_event(), weak = MX_HANDLE_INVALID, h;
    mx_system_info_t sys;
    uint32_t n = 0, avail = 0;
    check("query: one record about the system", mx_system_open(&system) == MX_OK &&
          mx_object_query(system, MX_INFO_SYSTEM, &sys, sizeof(sys), &n, &avail) == MX_OK && n == 1 && avail == 1 &&
          strncmp(sys.version, "MyOS", 4) == 0 && sys.processes > 1 && sys.page_size == 4096);
    check("query: a list cut short tells how long it is",
          mx_object_query(system, MX_INFO_PROCESSES, procs, 2 * sizeof(procs[0]) + 1, &n, &avail) == MX_OK &&
          n == 2 && avail > 2 &&
          mx_object_query(system, MX_INFO_PROCESSES, NULL, 0, &n, &avail) == MX_OK && n == 0 && avail > 2);
    int me = 0;
    mx_object_query(system, MX_INFO_PROCESSES, procs, sizeof(procs), &n, NULL);
    for(uint32_t i = 0; i < n; i++)
        me += procs[i].pid == getpid() && strcmp(procs[i].name, "systest") == 0 && procs[i].ppid == getppid();
    check("query: the process list has this program once", me == 1);
    check("query: bad topic, buffer or object",
          mx_object_query(system, MX_INFO_SYSTEM ^ 0x10000, &sys, sizeof(sys), NULL, NULL) == MX_ERR_INVALID_ARGS &&
          mx_object_query(system, MX_INFO_SYSTEM, &sys, sizeof(sys) - 1, NULL, NULL) == MX_ERR_BUFFER_TOO_SMALL &&
          mx_object_query(system, MX_INFO_SYSTEM, (void *) 0x10, sizeof(sys), NULL, NULL) == MX_ERR_BAD_ADDRESS &&
          mx_object_query(ev, MX_INFO_SYSTEM, &sys, sizeof(sys), NULL, NULL) == MX_ERR_INVALID_ARGS &&
          mx_process_open(ev, 1, &h) == MX_ERR_INVALID_ARGS);
    // Data needs READ; what kind of object it is needs nothing
    mx_object_info_t info;
    check("query: a handle without READ", mx_handle_duplicate(system, MX_RIGHT_TRANSFER, &weak) == MX_OK &&
          mx_object_query(weak, MX_INFO_SYSTEM, &sys, sizeof(sys), NULL, NULL) == MX_ERR_ACCESS_DENIED &&
          mx_object_get_info(weak, &info) == MX_OK && info.type == MX_OBJ_TYPE_SYSTEM);
    mx_handle_close(weak);
    mx_handle_close(ev);
    mx_handle_close(system);
}

// The record of handle h in pid's list (NULL: not there)
static mx_handle_record_t *find_handle(int32_t pid, mx_handle_t h, uint32_t *count) {
    uint32_t n = 0;
    if(query_process(pid, MX_INFO_PROCESS_HANDLES, recs, sizeof(recs), &n) != MX_OK)
        return NULL;
    if(count)
        *count = n;
    for(uint32_t i = 0; i < n && i < 256; i++)
        if(recs[i].handle == h)
            return &recs[i];
    return NULL;
}

static int object_listed(mx_koid_t koid, mx_object_record_t *out) {
    static mx_object_record_t list[2048];
    uint32_t n = 0;
    if(query_system(MX_INFO_OBJECTS, list, sizeof(list), &n) != MX_OK)
        return 0;
    for(uint32_t i = 0; i < n && i < 2048; i++)
        if(list[i].koid == koid) {
            if(out)
                *out = list[i];
            return 1;
        }
    return 0;
}

static pthread_mutex_t inspect_lock = PTHREAD_MUTEX_INITIALIZER;

static void *inspect_blocked(void *arg) {
    (void) arg;
    pthread_mutex_lock(&inspect_lock);
    pthread_mutex_unlock(&inspect_lock);
    return NULL;
}

// Threads: this thread runs, another one waits on a futex
static void test_inspect_threads(void) {
    static mx_thread_record_t th[16];
    uint32_t n = 0;
    check("inspect: threads of the caller (main thread running)",
          query_process(0, MX_INFO_PROCESS_THREADS, th, sizeof(th), &n) == MX_OK && n >= 1 && th[0].tid == getpid() &&
          th[0].state == MX_THREAD_RUNNING && th[0].affinity != 0);
    pthread_mutex_lock(&inspect_lock);
    pthread_t t;
    int futex = 0;
    if(pthread_create(&t, NULL, inspect_blocked, NULL) == 0) {
        for(int i = 0; i < 100 && !futex; i++) {
            n = 0;
            query_process(0, MX_INFO_PROCESS_THREADS, th, sizeof(th), &n);
            for(uint32_t j = 1; j < n && j < 16; j++)
                if(th[j].state == MX_THREAD_SLEEPING && strcmp(th[j].wait, "futex") == 0)
                    futex = 1;
            if(!futex)
                sleep_ms(10);
        }
        pthread_mutex_unlock(&inspect_lock);
        pthread_join(t, NULL);
    } else {
        pthread_mutex_unlock(&inspect_lock);
    }
    check("inspect: a second thread blocked on a mutex waits on a futex", futex);
}

static void test_inspect(char *self) {
    test_query();
    test_inspect_threads();
    mx_object_stats_t s0, s1;
    mx_status_t st0;
    st0 = query_system(MX_INFO_OBJECT_STATS, &s0, sizeof(s0), NULL);
    uint32_t sum = 0;
    for(uint32_t t = 0; t < MX_OBJ_TYPE_COUNT; t++)
        sum += s0.live[t];
    check("inspect: object stats (events made before, total = the sum)",
          st0 == MX_OK && s0.created[MX_OBJ_TYPE_EVENT] > 0 && s0.total == sum);
    mx_handle_t ev = new_event(), tm = new_timer(0), vmo = new_vmo(3 * 4096 + 1, 0);
    mx_handle_t c[2] = { 0, 0 };
    new_channel(0, c);
    mx_object_info_t iev, ic0, ic1, ivmo;
    mx_object_get_info(ev, &iev);
    mx_object_get_info(c[0], &ic0);
    mx_object_get_info(c[1], &ic1);
    mx_object_get_info(vmo, &ivmo);
    mx_object_signal(ev, 0, MX_SIGNAL_SIGNALED | MX_SIGNAL_USER(2));
    mx_channel_write(c[1], "x", 1, NULL, 0);
    mx_vmo_write(vmo, "y", 4096, 1, NULL);
    mx_timer_set(tm, MX_SEC(10), 0, MX_TIMER_RELATIVE);

    check("inspect: counts grew", query_system(MX_INFO_OBJECT_STATS, &s1, sizeof(s1), NULL) == MX_OK &&
          s1.live[MX_OBJ_TYPE_CHANNEL] >= s0.live[MX_OBJ_TYPE_CHANNEL] + 2 &&
          s1.created[MX_OBJ_TYPE_EVENT] > s0.created[MX_OBJ_TYPE_EVENT] && s1.live[MX_OBJ_TYPE_VMO] >= 1);

    uint32_t n = 0;
    mx_handle_record_t *r = find_handle(0, ev, &n);
    check("inspect: an event in the caller's list", r && n >= 5 && r->type == MX_OBJ_TYPE_EVENT &&
          r->koid == iev.koid && r->rights == MX_RIGHTS_EVENT && r->handle_count == 1 &&
          r->signals == (MX_SIGNAL_SIGNALED | MX_SIGNAL_USER(2)) && r->peer_koid == 0 && r->info[0] == 0);
    r = find_handle(getpid(), c[0], NULL);
    check("inspect: a channel end by pid: peer koid, readable, queued=1",
          r && r->type == MX_OBJ_TYPE_CHANNEL && r->koid == ic0.koid && r->peer_koid == ic1.koid &&
          r->rights == MX_RIGHTS_CHANNEL && (r->signals & MX_SIGNAL_READABLE) && strcmp(r->info, "queued=1") == 0);
    r = find_handle(0, vmo, NULL);
    check("inspect: a VMO: size and pages in use",
          r && r->type == MX_OBJ_TYPE_VMO && r->koid == ivmo.koid && strcmp(r->info, "size=12289 pages=1/4") == 0);
    r = find_handle(0, tm, NULL);
    check("inspect: an armed timer", r && r->type == MX_OBJ_TYPE_TIMER && strncmp(r->info, "armed next=", 11) == 0);

    mx_object_record_t o;
    check("inspect: the object list has the channel end",
          object_listed(ic0.koid, &o) && o.type == MX_OBJ_TYPE_CHANNEL && o.handle_count == 1 && o.ref_count >= 1);
    check("inspect: and its peer and details", o.peer_koid == ic1.koid && strcmp(o.info, "queued=1") == 0);

    // The other end goes to a child: its list shows it, with our end as peer
    mx_handle_t ph = 0;
    char *argv[] = { self, "htask", "spin", NULL };
    mx_status_t st = mx_process_spawn(self, argv, NULL, &c[1], 1, 0, &ph);
    mx_process_info_t pi = { 0 };
    mx_process_get_info(ph, &pi);
    int found = 0;
    uint32_t cn = 0;
    if(st == MX_OK && query_process(pi.pid, MX_INFO_PROCESS_HANDLES, recs, sizeof(recs), &cn) == MX_OK)
        for(uint32_t i = 0; i < cn; i++)
            if(recs[i].koid == ic1.koid && recs[i].peer_koid == ic0.koid)
                found = 1;
    check("inspect: a moved channel end is in the child's list", found);
    // Its one thread sleeps (sleep_ms in a loop) with a timeout
    static mx_thread_record_t th[8];
    uint32_t tn = 0;
    int asleep = 0;
    for(int i = 0; i < 100 && !asleep; i++) {
        tn = 0;
        if(query_process(pi.pid, MX_INFO_PROCESS_THREADS, th, sizeof(th), &tn) == MX_OK && tn == 1 && th[0].tid == pi.pid &&
           th[0].state == MX_THREAD_SLEEPING && strcmp(th[0].wait, "sleep") == 0 && th[0].timeout_ms >= 0)
            asleep = 1;
        else
            sleep_ms(20);
    }
    check("inspect: the child's thread sleeps (wait reason, timeout)", asleep);
    check("inspect: and no more in ours", find_handle(0, c[1], NULL) == NULL);
    r = find_handle(0, ph, NULL);
    char want[24];
    snprintf(want, sizeof(want), "pid=%d", pi.pid);
    check("inspect: a process handle", r && r->type == MX_OBJ_TYPE_PROCESS && strcmp(r->info, want) == 0);
    mx_process_kill(ph);
    int32_t status = 0;
    mx_process_wait(ph, MX_SEC(5), &status);
    waitpid(pi.pid, NULL, 0);
    check("inspect: how it ended is all that is left of it",
          mx_process_get_info(ph, &pi) == MX_OK && (pi.flags & MX_TASK_EXITED) &&
          mx_object_query(ph, MX_INFO_PROCESS_THREADS, th, sizeof(th), NULL, NULL) == MX_ERR_BAD_STATE);
    r = find_handle(0, ph, NULL);
    snprintf(want, sizeof(want), "pid=%d signal=9", pi.pid);
    check("inspect: an ended process", r && (r->signals & MX_SIGNAL_TERMINATED) && strcmp(r->info, want) == 0);
    r = find_handle(0, c[0], NULL);
    check("inspect: peer gone: no peer koid, PEER_CLOSED", r && r->peer_koid == 0 && (r->signals & MX_SIGNAL_PEER_CLOSED));
    mx_handle_close(ph);

    check("inspect: no such process NOT_FOUND",
          query_process(99999, MX_INFO_PROCESS_HANDLES, recs, sizeof(recs), &n) == MX_ERR_NOT_FOUND);
    // A closed handle leaves the lists
    mx_koid_t koid = iev.koid;
    mx_handle_close(ev);
    check("inspect: a closed event leaves both lists", find_handle(0, ev, NULL) == NULL && !object_listed(koid, NULL));
    mx_handle_close(c[0]);
    mx_handle_close(tm);
    mx_handle_close(vmo);

    mx_obj_type_t t = 0;
    check("inspect: type names", strcmp(mx_obj_type_name(MX_OBJ_TYPE_VMO), "vmo") == 0 &&
          mx_obj_type_from_name("channel", &t) == MX_OK && t == MX_OBJ_TYPE_CHANNEL &&
          mx_obj_type_from_name("nothing", &t) == MX_ERR_INVALID_ARGS);

    // The command runs (all processes, objects, counts)
    char *cmds[][4] = { { "handles", NULL }, { "handles", "-o", NULL }, { "handles", "-s", NULL },
                        { "handles", "-t", "channel", NULL } };
    int all = 1;
    for(int i = 0; i < 4; i++) {
        int pid = fork();
        if(pid == 0) {
            int fd = open("/dev/null", O_WRONLY);
            dup2(fd, 1);
            execvp("handles", cmds[i]);
            exit(99);
        }
        if(wait_status(pid) != 0)
            all = 0;
    }
    check("inspect: the handles command", all);
}

// One netctl request: the reply header in *rh, its body in out
static int netctl_call(mx_handle_t c, uint16_t op, const void *body, uint32_t len,
                       netctl_header_t *rh, void *out, uint32_t out_size) {
    static uint8_t buf[NETCTL_MSG_MAX];
    netctl_header_t h = {NETCTL_VERSION, op, 77, 0, 0, 0, 0};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), body, len);
    uint32_t n = 0, nh = 0;
    if(mx_channel_write(c, buf, (uint32_t) sizeof(h) + len, NULL, 0) != MX_OK ||
       mx_channel_read(c, buf, sizeof(buf), NULL, 0, &n, &nh) != MX_OK || n < sizeof(*rh))
        return -1;
    memcpy(rh, buf, sizeof(*rh));
    if(out)
        memcpy(out, buf + sizeof(*rh), n - sizeof(*rh) < out_size ? n - sizeof(*rh) : out_size);
    return rh->txid == 77 && rh->op == op ? 0 : -1;
}

static int wait_net_event(mx_handle_t ev, uint32_t want) {
    netctl_event_t e;
    uint32_t n, nh;
    mx_time_t deadline = mx_deadline_after(MX_SEC(2));
    while(mx_clock_get_monotonic() < deadline) {
        if(mx_channel_read_wait(ev, &e, sizeof(e), NULL, 0, MX_MSEC(200), &n, &nh) == MX_OK &&
           n == sizeof(e) && (e.events & want))
            return 1;
    }
    return 0;
}

// The kernel's network control channels (netd's only way to the kernel)
static void test_netctl() {
    mx_handle_t c = MX_HANDLE_INVALID, ev = MX_HANDLE_INVALID;
    netctl_header_t rh;
    static netctl_link_t links[8];
    static netctl_addr_t addrs[8];
    check("netctl: control and events channels",
          mx_net_connect(MX_NET_CONTROL, 0, &c) == MX_OK &&
          mx_net_connect(MX_NET_EVENTS, 0, &ev) == MX_OK &&
          mx_net_connect(7, 0, &(mx_handle_t){0}) == MX_ERR_INVALID_ARGS);
    int lo = 0;
    if(netctl_call(c, NETCTL_LINK_LIST, NULL, 0, &rh, links, sizeof(links)) == 0 && rh.status == 0)
        for(uint32_t i = 0; i < rh.count && i < 8; i++)
            if(strcmp(links[i].name, "lo") == 0 && (links[i].flags & IFF_LOOPBACK))
                lo = (int) links[i].ifindex;
    int have = 0;
    if(netctl_call(c, NETCTL_ADDR_LIST, NULL, 0, &rh, addrs, sizeof(addrs)) == 0 && rh.status == 0)
        for(uint32_t i = 0; i < rh.count && i < 8; i++)
            have |= (int) addrs[i].ifindex == lo && addrs[i].local.family == NETCTL_AF_INET &&
                    addrs[i].local.prefix_len == 8 && addrs[i].local.addr[0] == 127;
    check("netctl: LINK_LIST has lo, ADDR_LIST 127.0.0.1/8 on it", lo > 0 && have);
    check("netctl: an unknown op is refused in the reply",
          netctl_call(c, 0, NULL, 0, &rh, NULL, 0) == 0 && rh.status == -EOPNOTSUPP);
    check("netctl: the events channel is read-only, starts with a full event",
          mx_channel_write(ev, "x", 1, NULL, 0) == MX_ERR_ACCESS_DENIED &&
          wait_net_event(ev, NETCTL_EV_LINK));
    netctl_route_t r;
    memset(&r, 0, sizeof(r));
    r.ifindex = (uint32_t) lo;
    r.dst.family = NETCTL_AF_INET;
    r.dst.prefix_len = 24;
    memcpy(r.dst.addr, "\xc0\x00\x02\x00", 4);   // 192.0.2.0/24
    int added = netctl_call(c, NETCTL_ROUTE_ADD, &r, sizeof(r), &rh, NULL, 0) == 0 && rh.status == 0;
    check("netctl: ROUTE_ADD posts a ROUTE event", added && wait_net_event(ev, NETCTL_EV_ROUTE));
    check("netctl: ROUTE_DEL",
          netctl_call(c, NETCTL_ROUTE_DEL, &r, sizeof(r), &rh, NULL, 0) == 0 && rh.status == 0 &&
          netctl_call(c, NETCTL_ROUTE_DEL, &r, sizeof(r), &rh, NULL, 0) == 0 && rh.status == -ESRCH);
    mx_handle_close(c);
    mx_handle_close(ev);
}

/*
 * A process made step by step: its code, in memory of its own and without a C
 * library. step_code (rdi: the shared page, rsi: a value) writes the value and
 * its startup handles there and 4 bytes to descriptor 0, then ends with 7 once
 * step_thread, another thread of it, has set the word at 40
 */
extern const char step_code[], step_thread[], step_end[];
__asm__(".pushsection .rodata\n"
        "step_code:\n"
        "    mov %rdi, %rbx\n"
        "    mov %rsi, 8(%rbx)\n"
        "    lea 16(%rbx), %rdi\n"
        "    mov $4, %esi\n"
        "    mov $1046, %eax\n"        // startup_handles
        "    syscall\n"
        "    mov %rax, 32(%rbx)\n"
        "    xor %edi, %edi\n"
        "    lea 8(%rbx), %rsi\n"
        "    mov $4, %edx\n"
        "    mov $1, %eax\n"           // write
        "    syscall\n"
        "1:  mov $24, %eax\n"          // sched_yield
        "    syscall\n"
        "    cmpq $0, 40(%rbx)\n"
        "    je 1b\n"
        "    mov $7, %edi\n"
        "    mov $231, %eax\n"         // exit_group
        "    syscall\n"
        "step_thread:\n"
        "    mov %rsi, 40(%rdi)\n"
        "    xor %edi, %edi\n"
        "    mov $60, %eax\n"          // exit
        "    syscall\n"
        "step_end:\n"
        ".popsection\n");

static void test_process_steps() {
    const uint64_t code = MX_ASPACE_MIN, page = MX_ASPACE_MIN + 0x10000;
    const uint32_t RX = MX_VM_PERM_READ | MX_VM_PERM_EXECUTE;
    mx_handle_t p = 0, as = 0, t = 0, ev = new_event();
    mx_handle_t cv = new_vmo(4096, 0), dv = new_vmo(4096, 0);
    vmo_wr(cv, step_code, 0, step_end - step_code);
    volatile uint64_t *shared = (volatile uint64_t *) map(dv, 4096, RW, 0);
    int fds[2];
    if(shared == NULL || pipe(fds) < 0 || mx_process_create("steps", 0, MX_HANDLE_INVALID, &p, &as) != MX_OK) {
        check("process steps: create", 0);
        return;
    }
    mx_process_info_t pi;
    char path[32];
    mx_process_get_info(p, &pi);
    snprintf(path, sizeof(path), "/proc/%d", pi.pid);
    check("process steps: a new process has a pid, but nobody sees it",
          pi.pid > 0 && pi.flags == MX_TASK_NEW && access(path, F_OK) < 0 && waitpid(pi.pid, NULL, WNOHANG) < 0);

    uint64_t at = 0, extra = 0;
    check("process steps: VMOs mapped in its address space",
          mx_aspace_map(as, cv, code, 0, 4096, RX | MX_VM_SPECIFIC, &at) == MX_OK && at == code &&
          mx_aspace_map(as, dv, page, 0, 4096, RW | MX_VM_SPECIFIC, &at) == MX_OK && at == page &&
          mx_aspace_map(as, dv, 0, 0, 4096, RW, &extra) == MX_OK && extra > page &&
          mx_aspace_protect(as, extra, 4096, MX_VM_PERM_READ) == MX_OK && mx_aspace_unmap(as, extra, 4096) == MX_OK &&
          mx_aspace_protect(as, extra, 4096, RW) == MX_ERR_NO_MEMORY &&
          mx_aspace_map(as, dv, 0x1000, 0, 4096, RW | MX_VM_SPECIFIC, &at) == MX_ERR_INVALID_ARGS);

    mx_process_start_args_t a = {
        .handles = &ev, .num_handles = 1, .fds = &fds[1], .num_fds = 1,
        .regs = { .rip = 1ULL << 47, .rsp = page + 4096, .rdi = page, .rsi = 0x64636261 }
    };
    mx_thread_regs_t tr = { .rip = code + (step_thread - step_code), .rsp = page + 4096, .rdi = page, .rsi = 1 };
    int bad = -1, none = 999;
    mx_status_t s1 = mx_process_start(p, &a);
    a.regs.rip = code;
    a.fds = &none;
    mx_status_t s2 = mx_process_start(p, &a);
    a.fds = &fds[1];
    check("process steps: bad registers and descriptors refused, the handles stay",
          s1 == MX_ERR_INVALID_ARGS && s2 == MX_ERR_BAD_HANDLE && mx_object_signal(ev, 0, 0) == MX_OK);
    check("process steps: no thread starts before the process",
          mx_thread_create(p, &t) == MX_OK && mx_thread_start(t, &tr) == MX_ERR_BAD_STATE);
    char got[5] = "";
    s1 = mx_process_start(p, &a);
    check("process steps: it runs with its registers, handles and descriptors",
          s1 == MX_OK && read(fds[0], got, 4) == 4 && strcmp(got, "abcd") == 0 && shared[1] == 0x64636261 &&
          shared[4] == 1 && mx_object_signal(ev, 0, 0) == MX_ERR_BAD_HANDLE);
    check("process steps: listed now, started once", access(path, F_OK) == 0 &&
          mx_process_start(p, &a) == MX_ERR_BAD_STATE);
    s1 = mx_thread_start(t, &tr);
    s2 = mx_process_wait(p, MX_SEC(10), &bad);
    check("process steps: a thread started from outside, the end",
          s1 == MX_OK && s2 == MX_OK && MX_WAIT_EXITED(bad) && MX_WAIT_EXIT_CODE(bad) == 7);
    mx_handle_t late = 0;
    mx_status_t s3 = mx_thread_create(p, &late);
    check("process steps: nothing more after that",
          mx_thread_start(t, &tr) == MX_ERR_BAD_STATE && (s3 != MX_OK || mx_thread_start(late, &tr) == MX_ERR_BAD_STATE) &&
          mx_aspace_map(as, dv, 0, 0, 4096, RW, &at) == MX_ERR_BAD_STATE);
    mx_handle_close(late);
    mx_handle_close(t);
    mx_handle_close(as);
    mx_handle_close(p);

    // Never started: killed, or its last handle closed
    mx_process_create("killed", 0, MX_HANDLE_INVALID, &p, &as);
    s1 = mx_process_kill(p);
    s2 = mx_process_wait(p, 0, &bad);
    check("process steps: killed before it ran", s1 == MX_OK && s2 == MX_OK && bad == SIGKILL &&
          mx_process_start(p, &a) == MX_ERR_BAD_STATE &&
          mx_aspace_map(as, dv, 0, 0, 4096, RW, &at) == MX_ERR_BAD_STATE);
    mx_handle_close(p);
    mx_handle_close(as);
    mx_process_create("dropped", 0, MX_HANDLE_INVALID, &p, &as);
    mx_aspace_map(as, dv, 0, 0, 4096, RW, &at);
    mx_object_info_t io;
    mx_object_record_t rec;
    mx_object_get_info(as, &io);
    int before = object_listed(io.koid, &rec);
    mx_handle_close(as);
    int between = object_listed(io.koid, &rec);
    mx_handle_close(p);
    check("process steps: gone with its last handle, and its memory", before && between && !object_listed(io.koid, &rec));

    // A thread of this process, and only with the right to make one
    char *mine = map(cv, 4096, RX, 0);
    mx_handle_t self = 0;
    mx_process_self(&self);
    shared[5] = 0;
    tr.rip = (uint64_t) mine + (step_thread - step_code);
    tr.rsp = (uint64_t) shared + 4096;
    tr.rdi = (uint64_t) shared;
    s1 = mx_thread_create(self, &t);
    s2 = mx_thread_create(MX_HANDLE_INVALID, &t);
    s3 = mx_thread_start(t, &tr);
    check("process steps: a thread of the caller", s1 == MX_ERR_ACCESS_DENIED && s2 == MX_OK && s3 == MX_OK &&
          mx_object_wait_one(t, MX_SIGNAL_TERMINATED, MX_SEC(10), NULL) == MX_OK && shared[5] == 1);
    mx_handle_close(self);
    mx_handle_close(t);
    mx_handle_close(cv);
    mx_handle_close(dv);
    munmap(mine, 4096);
    munmap((void *) shared, 4096);
    close(fds[0]);
    close(fds[1]);
}

void test_kobjects(char *self, check_fn chk) {
    check = chk;
    test_inspect(self);
    test_timer();
    test_channel();
    test_channel_cycles();
    test_channel_cycle_race();
    test_wait_cancel();
    test_vmo();
    test_vmo_snapshot();
    test_process_steps();
    test_surface();
    test_libsys_helpers();
    test_registry();
    test_netctl();
}
