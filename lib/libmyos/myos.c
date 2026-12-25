/*
 * libmyos: the MyOS calls that musl doesn't have (myos.h), on top of musl and
 * libsys
 */
#include <myos.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <syscall_nr.h>
#include <libsys.h>
#include <libsys/svc.h>

unsigned long ticks(void) {
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
        return 0;
    return (unsigned long) ts.tv_sec * 1000 + (unsigned long) ts.tv_nsec / 1000000;
}

void msleep(unsigned long ms) {
    struct timespec ts = { (time_t) (ms / 1000), (long) (ms % 1000) * 1000000 };
    nanosleep(&ts, NULL);
}

long fsize(FILE *f) {
    struct stat st;
    if(f == NULL) {
        errno = EBADF;
        return -1;
    }
    if(fstat(fileno(f), &st) < 0)
        return -1;
    return st.st_size;
}

/* --- Terminal keys --------------------------------------------------------- */

int tty_raw(int fd, struct termios *saved) {
    struct termios t;
    if(tcgetattr(fd, &t) < 0)
        return -1;
    if(saved)
        *saved = t;
    t.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    t.c_iflag &= ~(ICRNL | INLCR | IGNCR | IXON);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    return tcsetattr(fd, TCSANOW, &t);
}

int tty_size(int fd, int *cols, int *rows) {
    struct winsize ws;
    if(ioctl(fd, TIOCGWINSZ, &ws) < 0 || ws.ws_col == 0 || ws.ws_row == 0)
        return -1;
    *cols = ws.ws_col;
    *rows = ws.ws_row;
    return 0;
}

// One byte: -2 after the timeout, -1 at the end (errno 0) or on an error
static int tty_byte(int fd, int timeout_ms) {
    struct pollfd pf = { fd, POLLIN, 0 };
    int r = poll(&pf, 1, timeout_ms);
    if(r <= 0)
        return r == 0 ? -2 : -1;
    unsigned char c;
    long n = read(fd, &c, 1);
    if(n == 1)
        return c;
    if(n == 0)
        errno = 0;
    return -1;
}

// The rest of a UTF-8 sequence that started with lead: the code point, U+FFFD if broken
static int utf8_rest(int fd, int lead) {
    int need, cp;
    if(lead >= 0xF0 && lead < 0xF5) {
        need = 3;
        cp = lead & 0x07;
    } else if(lead >= 0xE0 && lead < 0xF0) {
        need = 2;
        cp = lead & 0x0F;
    } else if(lead >= 0xC2 && lead < 0xE0) {
        need = 1;
        cp = lead & 0x1F;
    } else {
        return 0xFFFD;
    }
    int min = need == 1 ? 0x80 : need == 2 ? 0x800 : 0x10000;
    while(need--) {
        // The bytes of one key come together: a short wait is enough
        int c = tty_byte(fd, 30);
        if(c < 0 || (c & 0xC0) != 0x80)
            return 0xFFFD;
        cp = (cp << 6) | (c & 0x3F);
    }
    if(cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        return 0xFFFD;
    return cp;
}

int tty_readkey(int fd, int timeout_ms) {
    int c = tty_byte(fd, timeout_ms);
    if(c == -2)
        return 0;
    if(c < 0)
        return -1;
    if(c == '\r')
        return '\n';
    if(c == 127)
        return '\b';
    if(c >= 0x80)
        return utf8_rest(fd, c);
    if(c != 27)
        return c;
    // ESC [ x, ESC O x, ESC [ n ~ (a lone Esc: nothing follows soon)
    int c1 = tty_byte(fd, 30);
    if(c1 != '[' && c1 != 'O')
        return 27;
    int n = 0, k;
    while((k = tty_byte(fd, 30)) >= '0' && k <= '9')
        n = n * 10 + (k - '0');
    while(k == ';')     // modifiers (ESC [ 1 ; 5 C): ignored
        while((k = tty_byte(fd, 30)) >= '0' && k <= '9')
            ;
    switch(k) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT;
        case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        case '~':
            switch(n) {
                case 1: case 7: return KEY_HOME;
                case 4: case 8: return KEY_END;
                case 3: return KEY_DELETE;
                case 5: return KEY_PGUP;
                case 6: return KEY_PGDN;
            }
    }
    return 0;           // a key we don't know: as if nothing was typed
}

/* --- Starting programs ------------------------------------------------------ */

extern char **environ;

// The MyOS spawn call: 6 arguments, the 6th only with SPAWN_HANDLES
static int do_spawn(char *path, char *args, int flags, int pgid, const int32_t *handles, int count) {
    struct {
        uint64_t handles;
        uint32_t count;
        uint32_t reserved;
    } h = { (uint64_t) (uintptr_t) handles, (uint32_t) count, 0 };
    return (int) syscall(SYS_SPAWN, path, args, flags, pgid, environ, (flags & SPAWN_HANDLES) ? &h : NULL);
}

int spawn(char *path, char *args, int flags) {
    return do_spawn(path, args, flags & ~(SPAWN_GROUP | SPAWN_HANDLES), 0, NULL, 0);
}

int spawn_group(char *path, char *args, int flags, int pgid) {
    return do_spawn(path, args, (flags & ~SPAWN_HANDLES) | SPAWN_GROUP, pgid, NULL, 0);
}

int spawn_handles(char *path, char *args, int flags, int pgid, const int32_t *handles, int count) {
    flags = (flags & ~(SPAWN_GROUP | SPAWN_HANDLES)) | (pgid > 0 ? SPAWN_GROUP : 0) | SPAWN_HANDLES;
    return do_spawn(path, args, flags, pgid, handles, count);
}

// A regular file
static int is_program(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

pid_t spawnvp(const char *file, char *const argv[], int flags) {
    // The program: a name alone is looked for in PATH (like execvp)
    char path[256];
    if(strchr(file, '/') || (strlen(file) < sizeof(path) && is_program(file))) {
        if(strlen(file) >= sizeof(path)) {
            errno = ENAMETOOLONG;
            return -1;
        }
        strcpy(path, file);
    } else {
        const char *p = getenv("PATH");
        int found = 0;
        while(p && *p && !found) {
            size_t len = strcspn(p, ":");
            if(len + 1 + strlen(file) < sizeof(path)) {
                memcpy(path, p, len);
                path[len] = '/';
                strcpy(path + len + 1, file);
                found = is_program(path);
            }
            p += len;
            if(*p == ':')
                p++;
        }
        if(!found) {
            errno = ENOENT;
            return -1;
        }
    }
    // The arguments in one string: quoted when they have spaces (or are empty)
    char args[1024];
    size_t used = 0;
    args[0] = 0;
    for(int i = 1; argv[0] && argv[i]; i++) {
        const char *a = argv[i];
        int quote = a[0] == 0 || strchr(a, ' ') != NULL;
        size_t len = strlen(a);
        if(strchr(a, '"')) {
            errno = EINVAL;
            return -1;
        }
        if(used + len + 4 >= sizeof(args)) {
            errno = E2BIG;
            return -1;
        }
        used += sprintf(args + used, "%s%s%s%s", used ? " " : "", quote ? "\"" : "", a, quote ? "\"" : "");
    }
    // A registry channel of its own, if we have one
    mx_handle_t root, reg;
    if(mx_svc_root(&root) != MX_OK || mx_svc_clone(root, &reg) != MX_OK)
        return spawn(path, args, flags);
    int pid = spawn_handles(path, args, flags, 0, &reg, 1);
    if(pid < 0) {
        int e = errno;
        mx_handle_close(reg);
        errno = e;
    }
    return pid;
}
