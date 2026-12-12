/*
 * systest: timer, channel and memory object handles (include/lib/handle.h).
 * test_kobjects(self, check) is called by main in systest.c
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <sys/mman.h>
#include <pthread.h>
#include <handle.h>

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

static uint32_t signals_of(int h) {
    h_info_t in;
    return h_info(h, &in) == 0 ? in.signals : 0xFFFFFFFF;
}

static int handles_of(int h) {
    h_info_t in;
    return h_info(h, &in) == 0 ? (int) in.handles : -1;
}

static uint64_t koid_of(int h) {
    h_info_t in;
    return h_info(h, &in) == 0 ? in.koid : 0;
}

/* ------------------------------------------------------------------------- */
/* Timer                                                                     */
/* ------------------------------------------------------------------------- */

static void test_timer() {
    h_info_t in;
    uint32_t obs = 0;
    int t = h_timer_create(0);
    check("timer: create", t > 2048 && h_info(t, &in) == 0 && in.type == H_TYPE_TIMER &&
          in.rights == H_RIGHTS_TIMER && in.signals == 0);
    check("timer: create(bad flags) EINVAL", h_timer_create(5) == -1 && errno == EINVAL);
    check("timer: ack before it fired gives 0", h_timer_ack(t) == 0);

    int64_t t0 = mono_ns();
    int r = h_timer_set(t, 30000000LL, 0, H_TIMER_RELATIVE);
    int w = h_wait_one(t, H_SIGNAL_SIGNALED, 2000000000LL, &obs);
    int64_t dt = mono_ns() - t0;
    check("timer: one shot of 30 ms fires (SIGNALED) after 30 ms",
          r == 0 && w == 0 && (obs & H_SIGNAL_SIGNALED) && dt >= 29000000LL && dt < 1000000000LL);
    check("timer: ack gives 1 and clears SIGNALED",
          h_timer_ack(t) == 1 && signals_of(t) == 0 && h_timer_ack(t) == 0);
    sleep_ms(40);
    check("timer: a one shot timer fires once", signals_of(t) == 0 && h_timer_ack(t) == 0);

    // An absolute deadline already past fires at once
    r = h_timer_set(t, mono_ns() - 1000000, 0, 0);
    check("timer: absolute deadline in the past fires at once",
          r == 0 && h_wait_one(t, H_SIGNAL_SIGNALED, 1000000000LL, &obs) == 0 && h_timer_ack(t) == 1);

    // Periodic: 10 ms for ~65 ms
    t0 = mono_ns();
    r = h_timer_set(t, 10000000LL, 10000000LL, H_TIMER_RELATIVE);
    sleep_ms(65);
    int64_t n = h_timer_ack(t);
    check("timer: periodic 10 ms, ~6 firings in 65 ms counted by one ack", r == 0 && n >= 4 && n <= 8);
    w = h_wait_one(t, H_SIGNAL_SIGNALED, 1000000000LL, &obs);
    check("timer: periodic fires again after the ack", w == 0 && h_timer_ack(t) >= 1);
    check("timer: cancel clears SIGNALED and stops it",
          h_timer_cancel(t) == 0 && signals_of(t) == 0);
    sleep_ms(30);
    check("timer: nothing after cancel", signals_of(t) == 0 && h_timer_ack(t) == 0);

    // Setting it again replaces the old deadline
    t0 = mono_ns();
    h_timer_set(t, 5000000000LL, 0, H_TIMER_RELATIVE);
    h_timer_set(t, 10000000LL, 0, H_TIMER_RELATIVE);
    w = h_wait_one(t, H_SIGNAL_SIGNALED, 2000000000LL, &obs);
    dt = mono_ns() - t0;
    check("timer: set again replaces the deadline", w == 0 && dt < 1000000000LL && h_timer_ack(t) == 1);

    check("timer: period under 100 us EINVAL",
          h_timer_set(t, 0, 1000, H_TIMER_RELATIVE) == -1 && errno == EINVAL);
    check("timer: negative deadline / bad flags EINVAL",
          h_timer_set(t, -5, 0, 0) == -1 && errno == EINVAL && h_timer_set(t, 0, 0, 8) == -1 && errno == EINVAL);
    int ro = h_duplicate(t, H_RIGHT_READ | H_RIGHT_WAIT);
    check("timer: set and cancel need WRITE",
          ro > 0 && h_timer_set(ro, 0, 0, 0) == -1 && errno == EACCES && h_timer_cancel(ro) == -1 && errno == EACCES);
    int ev = h_event_create(0);
    check("timer calls on an event EINVAL", h_timer_set(ev, 0, 0, 0) == -1 && errno == EINVAL);
    h_close(ev);
    h_close(ro);

    // Waiting on two timers: the earlier one wakes the waiter
    int t2 = h_timer_create(0);
    h_timer_set(t, 200000000LL, 0, H_TIMER_RELATIVE);
    h_timer_set(t2, 20000000LL, 0, H_TIMER_RELATIVE);
    h_wait_item_t items[2] = { { t, H_SIGNAL_SIGNALED, 0, 0 }, { t2, H_SIGNAL_SIGNALED, 0, 0 } };
    t0 = mono_ns();
    r = h_wait_many(items, 2, 2000000000LL);
    dt = mono_ns() - t0;
    check("timer: wait_many on two timers returns with the earlier one",
          r == 1 && items[1].pending == H_SIGNAL_SIGNALED && items[0].pending == 0 && dt < 150000000LL);

    // Closing armed timers (one periodic) frees them: nothing fires into the void
    h_timer_set(t2, 1000000LL, 1000000LL, H_TIMER_RELATIVE);
    check("timer: closing armed timers", h_close(t) == 0 && h_close(t2) == 0);
    sleep_ms(5);
    int many[32], ok = 1;
    for(int i = 0; i < 32; i++) {
        many[i] = h_timer_create(0);
        ok = ok && many[i] > 0 && h_timer_set(many[i], (32 - i) * 1000000LL, 0, H_TIMER_RELATIVE) == 0;
    }
    for(int i = 0; i < 32 && ok; i++)
        ok = h_wait_one(many[i], H_SIGNAL_SIGNALED, 2000000000LL, NULL) == 0;
    for(int i = 0; i < 32; i++)
        h_close(many[i]);
    check("timer: 32 timers armed out of order all fire", ok);
}

/* ------------------------------------------------------------------------- */
/* Channel                                                                   */
/* ------------------------------------------------------------------------- */

static int ch_read(int h, void *buf, uint32_t nb, int32_t *hs, uint32_t nh, uint32_t *ab, uint32_t *ah) {
    return h_channel_read(h, buf, nb, hs, nh, ab, ah);
}

static void *delayed_writer(void *arg) {
    int h = (int) (long) arg;
    sleep_ms(20);
    h_channel_write(h, "late", 4, NULL, 0);
    return NULL;
}

static void test_channel() {
    int c[2] = {0, 0};
    h_info_t in;
    char buf[256];
    int32_t hs[8];
    uint32_t ab = 0, ah = 0;

    check("channel: create", h_channel_create(0, c) == 0 && c[0] > 2048 && c[1] > 2048 && c[0] != c[1]);
    check("channel: ends are channels with the default rights and WRITABLE",
          h_info(c[0], &in) == 0 && in.type == H_TYPE_CHANNEL && in.rights == H_RIGHTS_CHANNEL &&
          in.signals == H_SIGNAL_WRITABLE && signals_of(c[1]) == H_SIGNAL_WRITABLE);
    int *volatile bad = (int *) 0x10;
    check("channel: create(bad flags) EINVAL, bad pointer EFAULT",
          h_channel_create(1, c) == -1 && errno == EINVAL &&
          h_channel_create(0, bad) == -1 && errno == EFAULT);
    check("channel: read of an empty channel EAGAIN",
          ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == -1 && errno == EAGAIN);

    check("channel: write", h_channel_write(c[0], "hello", 5, NULL, 0) == 0);
    check("channel: the other end becomes READABLE", signals_of(c[1]) == (H_SIGNAL_READABLE | H_SIGNAL_WRITABLE));
    check("channel: read with a small buffer EMSGSIZE and the size",
          ch_read(c[1], buf, 3, hs, 8, &ab, &ah) == -1 && errno == EMSGSIZE && ab == 5 && ah == 0);
    memset(buf, 0, sizeof(buf));
    check("channel: read gets the message whole",
          ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 5 && ah == 0 && memcmp(buf, "hello", 5) == 0);
    check("channel: not READABLE once read", signals_of(c[1]) == H_SIGNAL_WRITABLE);

    // Order and both directions, empty messages too
    h_channel_write(c[0], "1", 1, NULL, 0);
    h_channel_write(c[0], "", 0, NULL, 0);
    h_channel_write(c[0], "333", 3, NULL, 0);
    h_channel_write(c[1], "back", 4, NULL, 0);
    int ok = ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 1 && buf[0] == '1';
    ok = ok && ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 0;
    ok = ok && ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 3 && memcmp(buf, "333", 3) == 0;
    ok = ok && ch_read(c[0], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ab == 4 && memcmp(buf, "back", 4) == 0;
    check("channel: messages in order, both ways, empty ones too", ok);
    check("channel: rights: no DUPLICATE on a channel end", h_duplicate(c[0], H_RIGHT_SAME_RIGHTS) == -1 && errno == EACCES);
    check("channel: too big a message EMSGSIZE",
          h_channel_write(c[0], buf, H_CHANNEL_MAX_BYTES + 1, NULL, 0) == -1 && errno == EMSGSIZE);
    check("channel: bad bytes pointer EFAULT",
          h_channel_write(c[0], (void *) 0x10, 4, NULL, 0) == -1 && errno == EFAULT);

    // A blocked reader is woken by a write from another thread
    pthread_t th;
    pthread_create(&th, NULL, delayed_writer, (void *) (long) c[0]);
    uint32_t obs = 0;
    int w = h_wait_one(c[1], H_SIGNAL_READABLE | H_SIGNAL_PEER_CLOSED, 2000000000LL, &obs);
    pthread_join(th, NULL);
    check("channel: wait_one READABLE woken by a write of another thread",
          w == 0 && (obs & H_SIGNAL_READABLE) && ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 &&
          ab == 4 && memcmp(buf, "late", 4) == 0);

    // Moving a handle
    int ev = h_event_create(0);
    uint64_t koid = koid_of(ev);
    int32_t send = ev;
    check("channel: write with an event handle", h_channel_write(c[0], "ev", 2, &send, 1) == 0);
    check("channel: the writer's handle is gone", h_info(ev, &in) == -1 && errno == EBADF);
    hs[0] = 0;
    check("channel: read with no room for its handle EMSGSIZE",
          ch_read(c[1], buf, sizeof(buf), hs, 0, &ab, &ah) == -1 && errno == EMSGSIZE && ab == 2 && ah == 1);
    check("channel: read gets the handle", ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 &&
          ab == 2 && ah == 1 && hs[0] > 2048);
    int ev2 = hs[0];
    check("channel: the received handle is the same event with the same rights",
          koid_of(ev2) == koid && h_info(ev2, &in) == 0 && in.rights == H_RIGHTS_EVENT && in.handles == 1 &&
          h_signal(ev2, 0, H_SIGNAL_SIGNALED) == 0 && signals_of(ev2) == H_SIGNAL_SIGNALED);

    // Failed writes keep the handles as they were
    int noxfer = h_duplicate(ev2, H_RIGHT_WAIT | H_RIGHT_DUPLICATE);
    send = noxfer;
    check("channel: a handle without TRANSFER EACCES, still there",
          h_channel_write(c[0], "x", 1, &send, 1) == -1 && errno == EACCES && h_info(noxfer, &in) == 0);
    int32_t two[2] = { ev2, ev2 };
    check("channel: the same handle twice EINVAL",
          h_channel_write(c[0], "x", 1, two, 2) == -1 && errno == EINVAL && h_info(ev2, &in) == 0);
    send = c[0];
    check("channel: an end through itself EINVAL",
          h_channel_write(c[0], "x", 1, &send, 1) == -1 && errno == EINVAL && h_info(c[0], &in) == 0);
    send = c[1];
    check("channel: the peer through the channel EINVAL",
          h_channel_write(c[0], "x", 1, &send, 1) == -1 && errno == EINVAL && h_info(c[1], &in) == 0);
    int32_t mixed[2] = { ev2, 12345 };
    check("channel: a bad handle in the list EBADF, the good one stays",
          h_channel_write(c[0], "x", 1, mixed, 2) == -1 && errno == EBADF && h_info(ev2, &in) == 0 &&
          signals_of(c[1]) == H_SIGNAL_WRITABLE);
    h_close(noxfer);

    // In flight a handle still counts; a closed reader closes it
    int keep = h_duplicate(ev2, H_RIGHT_SAME_RIGHTS);
    send = ev2;
    h_channel_write(c[0], "", 0, &send, 1);
    check("channel: a handle in flight still counts", handles_of(keep) == 2);

    // Queue full
    int c2[2];
    h_channel_create(0, c2);
    ok = 1;
    for(int i = 0; i < H_CHANNEL_MAX_QUEUE && ok; i++)
        ok = h_channel_write(c2[0], &i, sizeof(i), NULL, 0) == 0;
    check("channel: queue of 256 messages fills", ok);
    check("channel: then EAGAIN and the writer is not WRITABLE",
          h_channel_write(c2[0], "x", 1, NULL, 0) == -1 && errno == EAGAIN && !(signals_of(c2[0]) & H_SIGNAL_WRITABLE));
    int first = -1;
    ch_read(c2[1], &first, sizeof(first), NULL, 0, &ab, &ah);
    check("channel: one read makes it WRITABLE again", first == 0 && (signals_of(c2[0]) & H_SIGNAL_WRITABLE));

    // Peer closed: queued messages stay readable, then EPIPE
    h_channel_write(c2[1], "bye", 3, NULL, 0);
    check("channel: closing an end with a full queue", h_close(c2[1]) == 0);
    check("channel: PEER_CLOSED, not WRITABLE", signals_of(c2[0]) == (H_SIGNAL_READABLE | H_SIGNAL_PEER_CLOSED));
    check("channel: write to a closed peer EPIPE", h_channel_write(c2[0], "x", 1, NULL, 0) == -1 && errno == EPIPE);
    check("channel: what was queued is still read",
          ch_read(c2[0], buf, sizeof(buf), NULL, 0, &ab, &ah) == 0 && ab == 3 && memcmp(buf, "bye", 3) == 0);
    check("channel: then EPIPE", ch_read(c2[0], buf, sizeof(buf), NULL, 0, &ab, &ah) == -1 && errno == EPIPE &&
          signals_of(c2[0]) == H_SIGNAL_PEER_CLOSED);
    h_close(c2[0]);

    // An end sent through another channel is not closed while in flight
    int x[2];
    h_channel_create(0, x);
    send = x[1];
    ok = h_channel_write(c[0], "end", 3, &send, 1) == 0 && signals_of(x[0]) == H_SIGNAL_WRITABLE;
    check("channel: an end in flight: its peer sees no PEER_CLOSED", ok);
    // c[1] has: the message with ev2, then this one
    ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah);
    int got_ev = ah == 1 ? hs[0] : 0;
    ok = ch_read(c[1], buf, sizeof(buf), hs, 8, &ab, &ah) == 0 && ah == 1;
    int y = ok ? hs[0] : 0;
    ok = ok && h_channel_write(x[0], "via", 3, NULL, 0) == 0 &&
         ch_read(y, buf, sizeof(buf), NULL, 0, &ab, &ah) == 0 && ab == 3 && memcmp(buf, "via", 3) == 0;
    check("channel: an end received through a channel works", ok);
    check("channel: closing it gives PEER_CLOSED", h_close(y) == 0 && (signals_of(x[0]) & H_SIGNAL_PEER_CLOSED));
    h_close(x[0]);
    h_close(got_ev);

    // Closing the reader closes the handles queued for it
    send = got_ev = h_duplicate(keep, H_RIGHT_SAME_RIGHTS);
    h_channel_write(c[0], "", 0, &send, 1);
    int before = handles_of(keep);
    h_close(c[1]);
    check("channel: closing an end closes the handles in its queue", before == 2 && handles_of(keep) == 1);
    h_close(c[0]);
    h_close(keep);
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
    h_channel_create(0, a);
    h_channel_create(0, b);
    h_channel_create(0, c);
    int32_t send = a[0];
    // a[0] waits at b[1]
    int ok = h_channel_write(b[0], "a0", 2, &send, 1) == 0;
    check("channel cycle: an end through another channel", ok);
    // b[1] at a[0] would close the loop a[0] -> b[1] -> a[0]
    send = b[1];
    check("channel cycle: two ends in each other's queue EINVAL, the end stays",
          h_channel_write(a[1], "b1", 2, &send, 1) == -1 && errno == EINVAL && handles_of(b[1]) == 1);
    // Three channels: b[1] at c[1] is fine, then c[1] at a[0] would loop
    send = b[1];
    ok = h_channel_write(c[0], "b1", 2, &send, 1) == 0;
    send = c[1];
    check("channel cycle: three channels EINVAL",
          ok && h_channel_write(a[1], "c1", 2, &send, 1) == -1 && errno == EINVAL && handles_of(c[1]) == 1);
    // c[1] holds b[1], which holds a[0]: an unrelated end may still go to a[0]
    h_channel_create(0, d);
    send = d[0];
    check("channel cycle: an unrelated end into the same queue is fine",
          h_channel_write(a[1], "d0", 2, &send, 1) == 0);
    // An event in the message changes nothing: the check is per channel end
    ev = h_event_create(0);
    int32_t two[2] = { ev, c[1] };
    check("channel cycle: refused with an event beside it, both stay",
          h_channel_write(a[1], "x", 1, two, 2) == -1 && errno == EINVAL &&
          handles_of(ev) == 1 && handles_of(c[1]) == 1);
    h_close(ev);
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
          h_channel_write(b[0], "a0", 2, &send, 1) == 0);
    // A read that fails late puts the message with its end back
    ok = h_channel_read(b1, (void *) 1, sizeof(buf), hs, 4, &ab, &ah) == -1 && errno == EFAULT &&
         (signals_of(b1) & H_SIGNAL_READABLE);
    ok = ok && ch_read(b1, buf, sizeof(buf), hs, 4, &ab, &ah) == 0 && ah == 1;
    a0 = ok ? hs[0] : 0;
    check("channel cycle: a failed read keeps the end in the queue", ok);
    // Closing the holder closes what it holds: no leak without a loop
    send = a0;
    h_channel_write(b[0], "a0", 2, &send, 1);
    h_close(b1);
    check("channel cycle: closing the holder closes the end in its queue",
          (signals_of(a[1]) & H_SIGNAL_PEER_CLOSED) && (signals_of(b[0]) & H_SIGNAL_PEER_CLOSED));
    h_close(a[1]);
    h_close(b[0]);
    h_close(c[0]);
    h_close(c[1]);
    h_close(d0);
    h_close(d[1]);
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
    x->result = h_channel_write(x->via, "x", 1, &send, 1);
    return NULL;
}

static void test_channel_cycle_race() {
    int a[2], b[2];
    h_channel_create(0, a);
    h_channel_create(0, b);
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
        int mine = h_channel_write(a[1], "x", 1, &send, 1);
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
    h_close(a[0]);
    h_close(a[1]);
    h_close(b[0]);
    h_close(b[1]);
}

/* ------------------------------------------------------------------------- */
/* Closing a handle another thread waits on                                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    int h[2];
    int n;                      // 1: h_wait_one on h[0], 2: h_wait_many on both
    int64_t timeout;
    volatile int started;
    int result, err;
    uint32_t pending[2];
} waiter_t;

static void *waiter_thread(void *arg) {
    waiter_t *w = arg;
    w->started = 1;
    if(w->n == 1) {
        w->result = h_wait_one(w->h[0], H_SIGNAL_SIGNALED | H_SIGNAL_READABLE, w->timeout, &w->pending[0]);
    } else {
        h_wait_item_t it[2] = {
            { w->h[0], H_SIGNAL_SIGNALED, 0, 0 },
            { w->h[1], H_SIGNAL_SIGNALED, 0, 0 },
        };
        w->result = h_wait_many(it, 2, w->timeout);
        w->pending[0] = it[0].pending;
        w->pending[1] = it[1].pending;
    }
    w->err = errno;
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

    // h_wait_one: closing its handle ends the wait at once
    int ev = h_event_create(0);
    run_waiter(&w, 1, ev, 0, H_TIMEOUT_INFINITE);
    t = start_waiter(&w);
    int still = w.result == 12345;
    int64_t t0 = mono_ns();
    h_close(ev);
    pthread_join(t, NULL);
    check("wait cancel: h_wait_one ends with ECANCELED when another thread closes the handle",
          still && w.result == -1 && w.err == ECANCELED && (w.pending[0] & H_SIGNAL_HANDLE_CLOSED) &&
          mono_ns() - t0 < 1000000000LL);

    // h_wait_many: the closed one is marked, the other not
    int e1 = h_event_create(0), e2 = h_event_create(0);
    run_waiter(&w, 2, e1, e2, H_TIMEOUT_INFINITE);
    t = start_waiter(&w);
    h_close(e2);
    pthread_join(t, NULL);
    check("wait cancel: h_wait_many ECANCELED, HANDLE_CLOSED only on the closed item",
          w.result == -1 && w.err == ECANCELED && (w.pending[1] & H_SIGNAL_HANDLE_CLOSED) &&
          !(w.pending[0] & H_SIGNAL_HANDLE_CLOSED));
    h_close(e1);

    // Another handle to the same object: the wait goes on
    ev = h_event_create(0);
    int dup = h_duplicate(ev, H_RIGHT_SAME_RIGHTS);
    run_waiter(&w, 1, dup, 0, H_TIMEOUT_INFINITE);
    t = start_waiter(&w);
    h_close(ev);
    sleep_ms(30);
    still = w.result == 12345;
    h_signal(dup, 0, H_SIGNAL_SIGNALED);
    pthread_join(t, NULL);
    check("wait cancel: closing another handle to the object doesn't end the wait",
          still && w.result == 0 && (w.pending[0] & H_SIGNAL_SIGNALED) && !(w.pending[0] & H_SIGNAL_HANDLE_CLOSED));
    h_close(dup);

    // h_replace closes the old value
    ev = h_event_create(0);
    run_waiter(&w, 1, ev, 0, H_TIMEOUT_INFINITE);
    t = start_waiter(&w);
    int nev = h_replace(ev, H_RIGHT_SAME_RIGHTS);
    pthread_join(t, NULL);
    check("wait cancel: h_replace ends the wait on the old value",
          nev > 0 && w.result == -1 && w.err == ECANCELED);
    h_close(nev);

    // Sending it through a channel moves it out of the table
    int c[2];
    h_channel_create(0, c);
    ev = h_event_create(0);
    run_waiter(&w, 1, ev, 0, H_TIMEOUT_INFINITE);
    t = start_waiter(&w);
    int32_t send = ev;
    int wr = h_channel_write(c[0], "e", 1, &send, 1);
    pthread_join(t, NULL);
    check("wait cancel: a handle sent through a channel ends the wait on it",
          wr == 0 && w.result == -1 && w.err == ECANCELED);

    // A channel end closed while a thread waits for a message on it
    // c[1] has the message with the event (READABLE): empty it first
    char buf[4];
    int32_t hs[2];
    uint32_t ab, ah;
    ch_read(c[1], buf, sizeof(buf), hs, 2, &ab, &ah);
    h_close(hs[0]);
    run_waiter(&w, 1, c[1], 0, H_TIMEOUT_INFINITE);
    t = start_waiter(&w);
    h_close(c[1]);
    pthread_join(t, NULL);
    check("wait cancel: closing a channel end someone reads ends the wait",
          w.result == -1 && w.err == ECANCELED && (w.pending[0] & H_SIGNAL_HANDLE_CLOSED));
    h_close(c[0]);

    // A timed wait on a closed handle: ECANCELED, not ETIMEDOUT
    ev = h_event_create(0);
    run_waiter(&w, 1, ev, 0, 5000000000LL);
    t = start_waiter(&w);
    t0 = mono_ns();
    h_close(ev);
    pthread_join(t, NULL);
    check("wait cancel: a timed wait ends early with ECANCELED",
          w.result == -1 && w.err == ECANCELED && mono_ns() - t0 < 2000000000LL);

    // Many rounds of close right as the wait starts: always ends (the close
    // before the waiter is listed must not be missed)
    int ok = 1;
    for(int i = 0; i < 100 && ok; i++) {
        ev = h_event_create(0);
        run_waiter(&w, 1, ev, 0, 2000000000LL);
        pthread_create(&t, NULL, waiter_thread, &w);
        if(i & 1)
            sched_yield();
        h_close(ev);
        pthread_join(t, NULL);
        ok = w.result == -1 && (w.err == ECANCELED || w.err == EBADF);
    }
    check("wait cancel: close racing with the start of the wait (100 rounds): EBADF or ECANCELED, no timeout", ok);
}

/* ------------------------------------------------------------------------- */
/* Memory object                                                             */
/* ------------------------------------------------------------------------- */

static void test_vmo() {
    h_info_t in;
    uint64_t size = 0;
    char buf[64];
    int v = h_vmo_create(10000, 0);
    check("vmo: create", v > 2048 && h_info(v, &in) == 0 && in.type == H_TYPE_VMO && in.rights == H_RIGHTS_VMO &&
          h_vmo_get_size(v, &size) == 0 && size == 10000);
    check("vmo: too big EFBIG, bad flags EINVAL",
          h_vmo_create(H_VMO_MAX_SIZE + 1, 0) == -1 && errno == EFBIG && h_vmo_create(4096, 1) == -1 && errno == EINVAL);
    memset(buf, 'x', sizeof(buf));
    check("vmo: new memory reads as zeros", h_vmo_read(v, buf, 5000, 64) == 64 && buf[0] == 0 && buf[63] == 0);
    check("vmo: write across a page boundary", h_vmo_write(v, "abcdef", 4093, 6) == 6);
    memset(buf, 0, sizeof(buf));
    check("vmo: read it back", h_vmo_read(v, buf, 4093, 6) == 6 && memcmp(buf, "abcdef", 6) == 0);
    check("vmo: read at the end is short, after it 0",
          h_vmo_read(v, buf, 9990, 64) == 10 && h_vmo_read(v, buf, 20000, 8) == 0);
    check("vmo: write at the end is short, after it EFBIG",
          h_vmo_write(v, "0123456789AB", 9995, 12) == 5 && h_vmo_write(v, "x", 10000, 1) == -1 && errno == EFBIG);
    check("vmo: bad buffer EFAULT", h_vmo_read(v, (void *) 0x10, 0, 8) == -1 && errno == EFAULT);

    // Mapping: the size rounded up to pages (3)
    char *m = h_vmo_map(v, NULL, 3 * 4096, PROT_READ | PROT_WRITE, 0, 0);
    check("vmo: map", m != MAP_FAILED);
    if(m == MAP_FAILED)
        return;
    check("vmo: the mapping shows what was written", memcmp(m + 4093, "abcdef", 6) == 0);
    strcpy(m + 8192, "through the mapping");
    memset(buf, 0, sizeof(buf));
    check("vmo: a write to the mapping is in the object",
          h_vmo_read(v, buf, 8192, 20) == 20 && strcmp(buf, "through the mapping") == 0);
    char *m2 = h_vmo_map(v, NULL, 4096, PROT_READ, 0, 8192);
    check("vmo: a second mapping at an offset sees the same pages",
          m2 != MAP_FAILED && strcmp(m2, "through the mapping") == 0);
    m[8192] = 'T';
    check("vmo: ... at once", m2 != MAP_FAILED && m2[0] == 'T');
    if(m2 != MAP_FAILED)
        munmap(m2, 4096);
    check("vmo: map past the end / unaligned offset / bad flags EINVAL",
          h_vmo_map(v, NULL, 4 * 4096, PROT_READ, 0, 0) == MAP_FAILED && errno == EINVAL &&
          h_vmo_map(v, NULL, 4096, PROT_READ, 0, 100) == MAP_FAILED && errno == EINVAL &&
          h_vmo_map(v, NULL, 4096, PROT_READ, MAP_PRIVATE, 0) == MAP_FAILED && errno == EINVAL);

    // Rights
    int ro = h_duplicate(v, H_RIGHT_READ | H_RIGHT_MAP);
    char *r = h_vmo_map(ro, NULL, 4096, PROT_READ, 0, 4096);
    check("vmo: read only handle: PROT_WRITE EACCES, PROT_READ fine",
          h_vmo_map(ro, NULL, 4096, PROT_READ | PROT_WRITE, 0, 0) == MAP_FAILED && errno == EACCES &&
          r != MAP_FAILED && r[0] == 'd');
    check("vmo: ... and the mapping can't be made writable",
          r != MAP_FAILED && mprotect(r, 4096, PROT_READ | PROT_WRITE) == -1 && errno == EACCES);
    check("vmo: read only handle can't write", h_vmo_write(ro, "x", 0, 1) == -1 && errno == EACCES);
    int nomap = h_duplicate(v, H_RIGHT_READ | H_RIGHT_WRITE);
    check("vmo: no MAP right EACCES", h_vmo_map(nomap, NULL, 4096, PROT_READ, 0, 0) == MAP_FAILED && errno == EACCES);
    h_close(nomap);
    h_close(ro);
    if(r != MAP_FAILED)
        munmap(r, 4096);

    // fork shares the mapping (not the handle)
    int pid = fork();
    if(pid == 0) {
        strcpy(m, "from the child");
        exit(h_info(v, &in) == -1 ? 0 : 1);
    }
    memset(buf, 0, sizeof(buf));
    check("vmo: fork: the child writes into the shared mapping, has no handle",
          wait_status(pid) == 0 && h_vmo_read(v, buf, 0, 15) == 15 && strcmp(buf, "from the child") == 0);

    // Through a channel to another handle; the mapping outlives the handles
    int c[2];
    h_channel_create(0, c);
    int32_t send = h_duplicate(v, H_RIGHT_SAME_RIGHTS);
    int32_t got = 0;
    uint32_t ab, ah;
    int ok = h_channel_write(c[0], "vmo", 3, &send, 1) == 0 &&
             h_channel_read(c[1], buf, sizeof(buf), &got, 1, &ab, &ah) == 0 && ah == 1;
    char *m3 = ok ? h_vmo_map(got, NULL, 4096, PROT_READ | PROT_WRITE, 0, 0) : MAP_FAILED;
    check("vmo: sent through a channel and mapped: the same memory",
          m3 != MAP_FAILED && strcmp(m3, "from the child") == 0);
    h_close(c[0]);
    h_close(c[1]);
    h_close(got);
    h_close(v);
    check("vmo: mappings keep the memory after the last handle closed",
          m3 != MAP_FAILED && strcmp(m, "from the child") == 0 && (m3[1] = 'R', m[1] == 'R'));
    munmap(m, 3 * 4096);
    if(m3 != MAP_FAILED)
        munmap(m3, 4096);

    // Big and lazy: 64 MB costs nothing until touched
    int big = h_vmo_create(64 << 20, 0);
    char *bm = big > 0 ? h_vmo_map(big, NULL, 64 << 20, PROT_READ | PROT_WRITE, 0, 0) : MAP_FAILED;
    ok = bm != MAP_FAILED;
    if(ok) {
        bm[(64 << 20) - 1] = 7;
        ok = h_vmo_read(big, buf, (64 << 20) - 1, 1) == 1 && buf[0] == 7;
        munmap(bm, 64 << 20);
    }
    h_close(big);
    check("vmo: 64 MB object mapped whole, last byte shared", ok);
}

void test_kobjects(char *self, check_fn chk) {
    (void) self;
    check = chk;
    test_timer();
    test_channel();
    test_channel_cycles();
    test_channel_cycle_race();
    test_wait_cancel();
    test_vmo();
}
