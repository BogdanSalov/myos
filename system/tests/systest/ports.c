/*
 * systest: ports and counters through libsys, and what Linux makes of them: epoll, eventfd,
 * timerfd. test_ports(check) is called by main in systest.c
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <sys/socket.h>
#include <libsys.h>

typedef void (*check_fn)(char *what, int ok);
static check_fn check;

static mx_handle_t new_event(void) {
    mx_handle_t h = MX_HANDLE_INVALID;
    mx_event_create(0, &h);
    return h;
}

static mx_handle_t new_port(void) {
    mx_handle_t h = MX_HANDLE_INVALID;
    mx_port_create(0, &h);
    return h;
}

static mx_port_packet_t pk[64];

// Packets that are there now (in pk), or the status
static int wait_now(mx_handle_t port) {
    uint32_t n = 0;
    mx_status_t st = mx_port_wait(port, 0, pk, 64, &n);
    return st == MX_OK ? (int) n : st == MX_ERR_TIMED_OUT ? 0 : st;
}

static void test_port() {
    mx_handle_t p = new_port(), ev = new_event(), c[2];
    mx_channel_create(0, &c[0], &c[1]);
    check("port: a bound event: nothing, then its key and signal in every wait while it is set",
          mx_port_bind(p, ev, 7, MX_SIGNAL_SIGNALED | MX_SIGNAL_USER0, 0) == MX_OK && wait_now(p) == 0 &&
          mx_object_signal(ev, 0, MX_SIGNAL_SIGNALED) == MX_OK &&
          wait_now(p) == 1 && pk[0].key == 7 && pk[0].type == MX_PORT_PACKET_SIGNAL &&
          pk[0].signals == MX_SIGNAL_SIGNALED && wait_now(p) == 1 &&
          mx_object_signal(ev, MX_SIGNAL_SIGNALED, 0) == MX_OK && wait_now(p) == 0);

    mx_channel_write(c[0], "1", 1, NULL, 0);
    int ok = mx_port_bind(p, c[1], 8, MX_SIGNAL_READABLE, MX_PORT_EDGE) == MX_OK && wait_now(p) == 1 &&
             wait_now(p) == 0;
    mx_channel_write(c[0], "2", 1, NULL, 0);
    ok = ok && wait_now(p) == 1 && pk[0].key == 8;
    char b[4];
    mx_channel_read(c[1], b, sizeof(b), NULL, 0, NULL, NULL);
    check("port: EDGE: once for each message, not again because one of them was read", ok && wait_now(p) == 0);

    mx_object_signal(ev, 0, MX_SIGNAL_SIGNALED);
    ok = mx_port_bind(p, ev, 9, MX_SIGNAL_SIGNALED, MX_PORT_ONCE) == MX_OK && wait_now(p) == 1 && pk[0].key == 9;
    mx_object_signal(ev, 0, MX_SIGNAL_SIGNALED);
    check("port: ONCE: off after one packet, on again when bound again",
          ok && wait_now(p) == 0 && mx_port_bind(p, ev, 10, MX_SIGNAL_SIGNALED, 0) == MX_OK &&
          wait_now(p) == 1 && pk[0].key == 10);
    check("port: unbind", mx_port_unbind(p, ev) == MX_OK && wait_now(p) == 0 &&
          mx_port_unbind(p, ev) == MX_ERR_NOT_FOUND);

    // The binding goes with its handle and keeps no object alive
    mx_handle_t dup = MX_HANDLE_INVALID;
    mx_handle_duplicate(ev, MX_RIGHT_SAME_RIGHTS, &dup);
    mx_port_bind(p, dup, 11, MX_SIGNAL_SIGNALED, 0);
    ok = wait_now(p) == 1;
    mx_handle_close(dup);
    ok = ok && wait_now(p) == 0;
    mx_handle_close(c[1]);
    mx_signals_t obs = 0;
    check("port: closing a bound handle ends the binding, the object behind it dies",
          ok && mx_object_wait_one(c[0], MX_SIGNAL_PEER_CLOSED, 0, &obs) == MX_OK);
    mx_handle_close(c[0]);

    // More objects than one h_wait_many takes
    static mx_handle_t many[300];
    ok = 1;
    for(int i = 0; i < 300 && ok; i++)
        ok = (many[i] = new_event()) > 0 && mx_port_bind(p, many[i], (uint64_t) i, MX_SIGNAL_SIGNALED, 0) == MX_OK;
    ok = ok && wait_now(p) == 0;
    mx_object_signal(many[299], 0, MX_SIGNAL_SIGNALED);
    mx_object_signal(many[3], 0, MX_SIGNAL_SIGNALED);
    check("port: 300 events bound, the two that are set come in the order they were set",
          ok && wait_now(p) == 2 && pk[0].key == 299 && pk[1].key == 3);
    for(int i = 0; i < 300; i++)
        mx_object_signal(many[i], 0, MX_SIGNAL_SIGNALED);
    int seen = 0;
    static char got[300];
    for(int k = 0; k < 5; k++) {
        int n = wait_now(p);
        for(int i = 0; i < n; i++)
            if(pk[i].key < 300 && !got[pk[i].key]) {
                got[pk[i].key] = 1;
                seen++;
            }
    }
    check("port: with more ready than a wait gives, the next waits give the others", seen == 300);
    for(int i = 0; i < 300; i++)
        mx_handle_close(many[i]);

    // Packets of the program, ports bound to ports
    mx_handle_t q = new_port();
    mx_port_packet_t u = { .key = 77, .data = { 1, 2 } };
    mx_status_t bound = mx_port_bind(q, p, 5, MX_SIGNAL_READABLE, 0);
    int before = wait_now(q);
    mx_port_queue(p, &u);
    ok = bound == MX_OK && before == 0 && wait_now(q) == 1 && pk[0].key == 5 && wait_now(p) == 1 &&
         pk[0].type == MX_PORT_PACKET_USER && pk[0].key == 77 && pk[0].data[1] == 2 && wait_now(q) == 0;
    check("port: a packet of the program; it makes a port bound to another port ready", ok);
    check("port: a circle of ports is refused (LOOP)", mx_port_bind(p, q, 0, MX_SIGNAL_READABLE, 0) == MX_ERR_LOOP &&
          mx_port_bind(p, p, 0, MX_SIGNAL_READABLE, 0) == MX_ERR_LOOP);
    mx_handle_close(q);
    mx_handle_close(ev);
    mx_handle_close(p);
}

static void test_counter() {
    mx_handle_t c = MX_HANDLE_INVALID;
    uint64_t v = 0, one = 0;
    mx_signals_t obs = 0;
    mx_status_t st = mx_counter_create(0, 0, &c);
    int ok = st == MX_OK && mx_counter_take(c, 0, &v) == MX_ERR_SHOULD_WAIT && mx_counter_add(c, 3) == MX_OK &&
             mx_counter_add(c, 4) == MX_OK && mx_object_wait_one(c, MX_SIGNAL_READABLE, 0, &obs) == MX_OK &&
             mx_counter_take(c, MX_COUNTER_ONE, &one) == MX_OK && one == 1 && mx_counter_take(c, 0, &v) == MX_OK &&
             v == 6 && mx_object_wait_one(c, MX_SIGNAL_READABLE, 0, &obs) == MX_ERR_TIMED_OUT;
    check("counter: add, take 1, take the rest, READABLE while it isn't 0", ok);
    check("counter: an add past the end is refused, WRITABLE is back after a take",
          mx_counter_add(c, MX_COUNTER_MAX) == MX_OK && mx_counter_add(c, 1) == MX_ERR_SHOULD_WAIT &&
          mx_object_wait_one(c, MX_SIGNAL_WRITABLE, 0, &obs) == MX_ERR_TIMED_OUT &&
          mx_counter_take(c, 0, &v) == MX_OK && mx_object_wait_one(c, MX_SIGNAL_WRITABLE, 0, &obs) == MX_OK);
    mx_handle_close(c);
}

/* ---- The Linux calls ---- */

static struct epoll_event got_ev[16];

static int ep_now(int ep) {
    return epoll_wait(ep, got_ev, 16, 0);
}

static int ep_ctl(int ep, int op, int fd, uint32_t events) {
    struct epoll_event e = { .events = events, .data.fd = fd };
    return epoll_ctl(ep, op, fd, &e);
}

static void test_epoll() {
    int ep = epoll_create1(EPOLL_CLOEXEC), p[2], s[2];
    char b[8];
    pipe(p);
    check("epoll: level: a pipe with data in every wait, not after it was read",
          fcntl(ep, F_GETFD) == FD_CLOEXEC && ep_ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN) == 0 && ep_now(ep) == 0 &&
          write(p[1], "ab", 2) == 2 && ep_now(ep) == 1 && got_ev[0].events == EPOLLIN &&
          got_ev[0].data.fd == p[0] && ep_now(ep) == 1 && read(p[0], b, 8) == 2 && ep_now(ep) == 0);
    int ok = ep_ctl(ep, EPOLL_CTL_MOD, p[0], EPOLLIN | EPOLLET) == 0 && ep_now(ep) == 0;
    write(p[1], "ab", 2);
    ok = ok && ep_now(ep) == 1 && read(p[0], b, 1) == 1 && ep_now(ep) == 0;
    write(p[1], "c", 1);
    check("epoll: EPOLLET: once per write, not again after a partial read", ok && ep_now(ep) == 1 && ep_now(ep) == 0);
    check("epoll: EPOLLONESHOT: once, until EPOLL_CTL_MOD",
          ep_ctl(ep, EPOLL_CTL_MOD, p[0], EPOLLIN | EPOLLONESHOT) == 0 && ep_now(ep) == 1 && ep_now(ep) == 0 &&
          ep_ctl(ep, EPOLL_CTL_MOD, p[0], EPOLLIN | EPOLLONESHOT) == 0 && ep_now(ep) == 1);

    int file = open("/tmp/epoll.txt", O_CREAT | O_RDWR, 0600);
    int e1 = ep_ctl(ep, EPOLL_CTL_ADD, p[0], EPOLLIN) == -1 ? errno : 0;
    int e2 = ep_ctl(ep, EPOLL_CTL_DEL, p[1], 0) == -1 ? errno : 0;
    int e3 = ep_ctl(ep, EPOLL_CTL_ADD, file, EPOLLIN) == -1 ? errno : 0;
    int e4 = ep_ctl(ep, EPOLL_CTL_ADD, ep, EPOLLIN) == -1 ? errno : 0;
    int e5 = epoll_wait(p[0], got_ev, 1, 0) == -1 ? errno : 0;
    check("epoll: errors: added twice EEXIST, not there ENOENT, a regular file EPERM, itself and no epoll EINVAL",
          e1 == EEXIST && e2 == ENOENT && e3 == EPERM && e4 == EINVAL && e5 == EINVAL);
    close(file);
    remove("/tmp/epoll.txt");

    // The open file counts, not the descriptor
    int d = dup(p[0]);
    ep_ctl(ep, EPOLL_CTL_MOD, p[0], EPOLLIN);
    close(p[0]);
    ok = ep_now(ep) == 1;
    close(d);
    check("epoll: a file stays watched until its last descriptor is closed", ok && ep_now(ep) == 0);
    close(p[1]);

    // Hang-ups are told without being asked for; an epoll in an epoll
    socketpair(AF_UNIX, SOCK_STREAM, 0, s);
    int outer = epoll_create1(0);
    ep_ctl(ep, EPOLL_CTL_ADD, s[0], EPOLLIN | EPOLLRDHUP);
    ok = ep_ctl(outer, EPOLL_CTL_ADD, ep, EPOLLIN) == 0 && ep_now(outer) == 0;
    shutdown(s[1], SHUT_WR);
    ok = ok && ep_now(outer) == 1 && got_ev[0].data.fd == ep && ep_now(ep) == 1 &&
         got_ev[0].events == (EPOLLIN | EPOLLRDHUP);
    close(s[1]);
    check("epoll: a socket: EPOLLRDHUP, then EPOLLHUP; seen through a second epoll",
          ok && ep_now(ep) == 1 && (got_ev[0].events & EPOLLHUP));
    int e6 = ep_ctl(ep, EPOLL_CTL_ADD, outer, EPOLLIN) == -1 ? errno : 0;
    check("epoll: a circle ELOOP", e6 == ELOOP);
    close(outer);
    close(s[0]);
    close(ep);
}

static void *add_later(void *arg) {
    usleep(50000);
    eventfd_write((int) (long) arg, 5);
    return NULL;
}

static void test_eventfd() {
    eventfd_t v = 0;
    int e = eventfd(0, 0), sem = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    pthread_t th;
    pthread_create(&th, NULL, add_later, (void *) (long) e);
    int ok = eventfd_read(e, &v) == 0 && v == 5;
    pthread_join(th, NULL);
    check("eventfd: a read waits for a write", ok);
    ok = eventfd_read(sem, &v) == 0 && v == 1 && eventfd_read(sem, &v) == 0 && v == 1;
    check("eventfd: EFD_SEMAPHORE gives 1 at a time, then EAGAIN", ok && eventfd_read(sem, &v) == -1 && errno == EAGAIN);
    close(e);
    close(sem);
}

static void test_timerfd() {
    int t = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC), ep = epoll_create1(0);
    ep_ctl(ep, EPOLL_CTL_ADD, t, EPOLLIN);
    struct itimerspec it = { .it_value = { 0, 30000000 }, .it_interval = { 0, 10000000 } }, left;
    uint64_t n = 0;
    timerfd_settime(t, 0, &it, NULL);
    int ok = timerfd_gettime(t, &left) == 0 && left.it_value.tv_sec == 0 && left.it_value.tv_nsec > 0 &&
             left.it_value.tv_nsec <= 30000000 && left.it_interval.tv_nsec == 10000000;
    ok = ok && ep_now(ep) == 0 && epoll_wait(ep, got_ev, 1, 2000) == 1;
    usleep(30000);
    check("timerfd: a period: epoll wakes, read gives how many times it fired",
          ok && read(t, &n, sizeof(n)) == sizeof(n) && n >= 3);
    // A time of the calendar, already past: at once; 0 turns it off
    int r = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK);
    struct itimerspec at = { .it_value = { 1, 0 } }, off = { { 0, 0 }, { 0, 0 } };
    struct pollfd pf = { r, POLLIN, 0 };
    timerfd_settime(r, TFD_TIMER_ABSTIME, &at, NULL);
    ok = poll(&pf, 1, 2000) == 1 && read(r, &n, sizeof(n)) == sizeof(n) && n == 1;
    timerfd_settime(t, 0, &off, NULL);
    check("timerfd: TFD_TIMER_ABSTIME of CLOCK_REALTIME; 0 disarms",
          ok && read(r, &n, sizeof(n)) == -1 && errno == EAGAIN && timerfd_gettime(t, &left) == 0 &&
          left.it_value.tv_sec == 0 && left.it_value.tv_nsec == 0);
    close(r);
    close(t);
    close(ep);
}

/*
 * No wake-up may be lost: writers fill pipes in their own rhythm, two threads wait on one
 * epoll with EPOLLET and read each pipe until it is empty. With one lost, bytes stay
 */
#define RACE_PIPES      8
#define RACE_BYTES      4000

static int race_ep, race_pipe[RACE_PIPES][2];
static volatile int race_got, race_stop;

static void *race_writer(void *arg) {
    int me = (int) (long) arg;
    for(int i = 0; i < RACE_BYTES; i++) {
        int k = (i * 7 + me) % RACE_PIPES;
        while(write(race_pipe[k][1], "x", 1) != 1)
            sched_yield();
    }
    return NULL;
}

static void *race_reader(void *arg) {
    (void) arg;
    struct epoll_event ev[3];
    char b[64];
    while(!race_stop) {
        int n = epoll_wait(race_ep, ev, 3, 200);
        for(int i = 0; i < n; i++) {
            long r;
            while((r = read(ev[i].data.fd, b, sizeof(b))) > 0)
                __atomic_add_fetch(&race_got, (int) r, __ATOMIC_RELAXED);
        }
    }
    return NULL;
}

static void test_race() {
    race_ep = epoll_create1(0);
    for(int i = 0; i < RACE_PIPES; i++) {
        pipe2(race_pipe[i], O_NONBLOCK);
        ep_ctl(race_ep, EPOLL_CTL_ADD, race_pipe[i][0], EPOLLIN | EPOLLET);
    }
    pthread_t th[4];
    for(int i = 0; i < 4; i++)
        pthread_create(&th[i], NULL, i < 2 ? race_writer : race_reader, (void *) (long) i);
    pthread_join(th[0], NULL);
    pthread_join(th[1], NULL);
    for(int i = 0; i < 500 && race_got < 2 * RACE_BYTES; i++)
        usleep(10000);
    race_stop = 1;
    pthread_join(th[2], NULL);
    pthread_join(th[3], NULL);
    check("epoll: two writers, two waiting threads, EPOLLET: every byte arrives", race_got == 2 * RACE_BYTES);
    for(int i = 0; i < RACE_PIPES; i++) {
        close(race_pipe[i][0]);
        close(race_pipe[i][1]);
    }
    close(race_ep);
}

void test_ports(check_fn chk) {
    check = chk;
    test_port();
    test_counter();
    test_epoll();
    test_eventfd();
    test_timerfd();
    test_race();
}
