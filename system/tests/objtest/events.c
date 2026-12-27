/*
 * Events subscribed to other objects: files, directories, the system, other events
 */

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <libsys.h>
#include "objtest.h"

#define DIR_PATH    "/tmp/events"

static mx_handle_t new_event(void) {
    mx_handle_t h = MX_HANDLE_INVALID;
    mx_event_create(0, &h);
    return h;
}

// The signals the event has; they are cleared
static mx_signals_t take(mx_handle_t ev) {
    mx_signals_t s = 0;
    mx_object_wait_one(ev, MX_SIGNAL_SIGNALED | MX_SIGNAL_USER_ALL, 0, &s);
    mx_object_signal(ev, s, 0);
    return s;
}

static mx_handle_t open_handle(const char *path, int flags) {
    mx_handle_t h = MX_HANDLE_INVALID;
    int fd = open(path, flags, 0644);
    if(fd >= 0) {
        mx_handle_from_fd(fd, MX_RIGHT_SAME_RIGHTS, &h);
        close(fd);
    }
    return h;
}

static void test_files(void) {
    mx_handle_t ev = new_event(), other = new_event();
    mkdir(DIR_PATH, 0755);
    mx_handle_t dir = open_handle(DIR_PATH, O_RDONLY | O_DIRECTORY);
    int ok = mx_event_subscribe(ev, dir, MX_SIGNAL_CHANGED, MX_SIGNAL_SIGNALED) == MX_OK &&
             mx_event_subscribe(other, dir, MX_SIGNAL_CHANGED, MX_SIGNAL_USER(2)) == MX_OK && take(ev) == 0;
    int fd = open(DIR_PATH "/a", O_CREAT | O_RDWR, 0644);
    check("event: a new file in a directory; each subscriber gets it, also later and with its own signal",
          ok && fd >= 0 && take(ev) == MX_SIGNAL_SIGNALED && take(ev) == 0 && take(other) == MX_SIGNAL_USER(2));

    mx_handle_t file = open_handle(DIR_PATH "/a", O_RDONLY);
    ok = mx_event_subscribe(ev, file, MX_SIGNAL_CHANGED, MX_SIGNAL_USER0) == MX_OK && take(ev) == 0;
    ok = ok && write(fd, "x", 1) == 1 && take(ev) == MX_SIGNAL_USER0;
    ok = ok && ftruncate(fd, 0) == 0 && take(ev) == MX_SIGNAL_USER0;
    close(fd);
    check("event: a write and a truncate are news of the file, for its directory only when it is closed",
          ok && take(ev) == MX_SIGNAL_SIGNALED);

    ok = rename(DIR_PATH "/a", DIR_PATH "/b") == 0 && take(ev) == (MX_SIGNAL_SIGNALED | MX_SIGNAL_USER0);
    ok = ok && unlink(DIR_PATH "/b") == 0 && take(ev) == (MX_SIGNAL_SIGNALED | MX_SIGNAL_USER0);
    check("event: rename and unlink are news of both, one event tells them apart", ok);

    mx_handle_close(file);
    ok = mx_event_unsubscribe(ev, dir) == MX_OK && mx_event_unsubscribe(ev, dir) == MX_ERR_NOT_FOUND;
    ok = ok && mkdir(DIR_PATH "/sub", 0755) == 0 && take(ev) == 0 && take(other) == MX_SIGNAL_USER(2);
    mx_handle_close(dir);
    ok = ok && rmdir(DIR_PATH "/sub") == 0 && take(other) == 0;
    check("event: unsubscribe and closing the handle end a subscription", ok);

    mx_handle_t proc = open_handle("/proc", O_RDONLY | O_DIRECTORY);
    check("event: news that an object doesn't have is NOT_SUPPORTED, a plain wait for news INVALID_ARGS",
          mx_event_subscribe(ev, proc, MX_SIGNAL_CHANGED, MX_SIGNAL_SIGNALED) == MX_ERR_NOT_SUPPORTED &&
          mx_object_wait_one(proc, MX_SIGNAL_CHANGED, 0, NULL) == MX_ERR_INVALID_ARGS);
    mx_handle_close(proc);
    rmdir(DIR_PATH);
    mx_handle_close(ev);
    mx_handle_close(other);
}

static void test_system(void) {
    mx_handle_t ev = new_event(), system = MX_HANDLE_INVALID;
    mkdir(DIR_PATH, 0755);
    mx_handle_t tmp = open_handle("/tmp", O_RDONLY | O_DIRECTORY);
    int ok = mx_system_open(&system) == MX_OK &&
             mx_event_subscribe(ev, system, MX_SIGNAL_MOUNTS, MX_SIGNAL_SIGNALED) == MX_OK &&
             mx_event_subscribe(ev, tmp, MX_SIGNAL_CHANGED, MX_SIGNAL_USER0) == MX_OK && take(ev) == 0;
    ok = ok && mount("tmpfs", DIR_PATH, "tmpfs", 0, NULL) == 0 && take(ev) == (MX_SIGNAL_SIGNALED | MX_SIGNAL_USER0);
    mkdir(DIR_PATH "/d", 0755);
    DIR *inside = opendir(DIR_PATH "/d");
    mx_handle_t dir = open_handle(DIR_PATH "/d", O_RDONLY | O_DIRECTORY);
    int watched = inside && mx_event_subscribe(ev, dir, MX_SIGNAL_CHANGED, MX_SIGNAL_USER(1)) == MX_OK;
    ok = ok && take(ev) == 0 && umount(DIR_PATH) == 0;
    mx_signals_t got = take(ev);
    check("event: mount and umount are news of the system and of the directory around",
          ok && (got & ~MX_SIGNAL_USER(1)) == (MX_SIGNAL_SIGNALED | MX_SIGNAL_USER0));
    struct stat st;
    errno = 0;
    check("event: who watches a directory doesn't keep its disk, and is told that it went",
          watched && (got & MX_SIGNAL_USER(1)) && readdir(inside) == NULL && fstat(dirfd(inside), &st) == 0);
    if(inside)
        closedir(inside);
    mx_handle_close(dir);
    mx_handle_close(system);
    mx_handle_close(tmp);
    mx_handle_close(ev);
    rmdir(DIR_PATH);
}

static void test_objects(void) {
    // Any object, any signal: a channel's messages, a program's own signals to many
    mx_handle_t ev = new_event(), c[2], shared = new_event(), second = new_event(), port = MX_HANDLE_INVALID;
    mx_channel_create(0, &c[0], &c[1]);
    mx_channel_write(c[0], "1", 1, NULL, 0);
    char b[4];
    int ok = mx_event_subscribe(ev, c[1], MX_SIGNAL_READABLE, MX_SIGNAL_SIGNALED) == MX_OK &&
             take(ev) == MX_SIGNAL_SIGNALED && take(ev) == 0;
    mx_channel_write(c[0], "2", 1, NULL, 0);
    mx_channel_read(c[1], b, sizeof(b), NULL, 0, NULL, NULL);
    mx_channel_read(c[1], b, sizeof(b), NULL, 0, NULL, NULL);
    ok = ok && take(ev) == MX_SIGNAL_SIGNALED;
    ok = ok && mx_event_subscribe(ev, c[1], MX_SIGNAL_PEER_CLOSED, MX_SIGNAL_USER(7)) == MX_OK;
    mx_channel_write(c[0], "3", 1, NULL, 0);
    ok = ok && take(ev) == 0;
    mx_handle_close(c[0]);
    check("event: states: one that is there counts, one that came and went too; again: replaced",
          ok && take(ev) == MX_SIGNAL_USER(7));
    mx_handle_close(c[1]);

    ok = mx_event_subscribe(ev, shared, MX_SIGNAL_USER0, MX_SIGNAL_SIGNALED) == MX_OK &&
         mx_event_subscribe(second, shared, MX_SIGNAL_USER0, MX_SIGNAL_SIGNALED) == MX_OK;
    mx_object_signal(shared, 0, MX_SIGNAL_USER0);
    ok = ok && take(ev) && take(second);
    mx_object_signal(shared, 0, MX_SIGNAL_USER0);
    check("event: a program tells many subscribers, each time anew", ok && take(ev) && take(second));

    mx_port_create(0, &port);
    check("event: circles are refused (LOOP)",
          mx_event_subscribe(shared, ev, MX_SIGNAL_SIGNALED, MX_SIGNAL_USER0) == MX_ERR_LOOP &&
          mx_event_subscribe(second, ev, MX_SIGNAL_SIGNALED, MX_SIGNAL_USER0) == MX_ERR_LOOP &&
          mx_event_subscribe(ev, ev, MX_SIGNAL_SIGNALED, MX_SIGNAL_USER0) == MX_ERR_LOOP &&
          mx_event_subscribe(ev, port, MX_SIGNAL_READABLE, MX_SIGNAL_USER0) == MX_ERR_LOOP);

    mx_handle_t weak = MX_HANDLE_INVALID;
    mx_handle_duplicate(ev, MX_RIGHT_WAIT, &weak);
    check("event: subscribe: no rights, nothing to set, not an event",
          mx_event_subscribe(weak, second, MX_SIGNAL_USER0, MX_SIGNAL_SIGNALED) == MX_ERR_ACCESS_DENIED &&
          mx_event_subscribe(ev, second, MX_SIGNAL_USER0, 0) == MX_ERR_INVALID_ARGS &&
          mx_event_subscribe(ev, second, 0, MX_SIGNAL_SIGNALED) == MX_ERR_INVALID_ARGS &&
          mx_event_subscribe(ev, second, MX_SIGNAL_USER0, MX_SIGNAL_READABLE) == MX_ERR_INVALID_ARGS &&
          mx_event_subscribe(port, second, MX_SIGNAL_USER0, MX_SIGNAL_SIGNALED) == MX_ERR_INVALID_ARGS);
    mx_handle_close(weak);
    mx_handle_close(ev);
    mx_object_signal(shared, 0, MX_SIGNAL_USER0);       // one subscriber is gone
    mx_handle_close(shared);
    mx_handle_close(second);
    mx_handle_close(port);
}

void test_events(void) {
    test_files();
    test_system();
    test_objects();
}
