/*
 * Terminals: termios, pseudo-terminals, sessions and process groups
 * (kernel/include/shared/termios.h, unistd.h)
 */

#include <types.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <system_calls.h>
#include <termios.h>
#include <poll.h>

int tcgetattr(int fd, struct termios *t) {
    return ioctl(fd, TCGETS, t);
}

int tcsetattr(int fd, int when, const struct termios *t) {
    unsigned long req = when == TCSAFLUSH ? TCSETSF : when == TCSADRAIN ? TCSETSW : TCSETS;
    if(when < TCSANOW || when > TCSAFLUSH) {
        errno = EINVAL;
        return -1;
    }
    return ioctl(fd, req, (void *) t);
}

void cfmakeraw(struct termios *t) {
    t->c_iflag &= ~(tcflag_t) (BRKINT | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    t->c_oflag &= ~(tcflag_t) OPOST;
    t->c_lflag &= ~(tcflag_t) (ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t->c_cflag = (t->c_cflag & ~(tcflag_t) CSIZE) | CS8;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

int tcdrain(int fd) {
    return ioctl(fd, TCSBRK, (void *) 1);
}

int tcflush(int fd, int queue) {
    return ioctl(fd, TCFLSH, (void *) (long) queue);
}

int tcflow(int fd, int action) {
    return ioctl(fd, TCXONC, (void *) (long) action);
}

int tcsendbreak(int fd, int duration) {
    (void) duration;
    return ioctl(fd, TCSBRK, (void *) 0);
}

int tcgetpgrp(int fd) {
    int pgid;
    return ioctl(fd, TIOCGPGRP, &pgid) < 0 ? -1 : pgid;
}

int tcsetpgrp(int fd, int pgid) {
    return ioctl(fd, TIOCSPGRP, &pgid);
}

int tcgetsid(int fd) {
    int sid;
    return ioctl(fd, TIOCGSID, &sid) < 0 ? -1 : sid;
}

int posix_openpt(int flags) {
    return open("/dev/ptmx", flags);
}

int grantpt(int fd) {
    (void) fd;
    return 0;
}

int unlockpt(int fd) {
    (void) fd;
    return 0;
}

int ptsname_r(int fd, char *buf, size_t len) {
    int n;
    if(ioctl(fd, TIOCGPTN, &n) < 0)
        return errno;
    char num[12];
    itoa(n, num, 10);
    if((size_t) (strlen("/dev/pts/") + strlen(num) + 1) > len) {
        errno = ERANGE;
        return ERANGE;
    }
    strcpy(buf, "/dev/pts/");
    strcat(buf, num);
    return 0;
}

char *ptsname(int fd) {
    static char name[24];
    return ptsname_r(fd, name, sizeof(name)) == 0 ? name : NULL;
}

int openpty(int *master, int *slave, char *name, const struct termios *t, const struct winsize *ws) {
    char path[24];
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if(m < 0)
        return -1;
    if(ptsname_r(m, path, sizeof(path)) != 0) {
        close(m);
        return -1;
    }
    int s = open(path, O_RDWR);
    if(s < 0) {
        close(m);
        return -1;
    }
    if((t && tcsetattr(s, TCSANOW, t) < 0) || (ws && ioctl(s, TIOCSWINSZ, (void *) ws) < 0)) {
        close(s);
        close(m);
        return -1;
    }
    if(name)
        strcpy(name, path);
    *master = m;
    *slave = s;
    return 0;
}

int setsid() {
    return (int) syscall(SYS_SETSID, 0, 0, 0, 0, 0);
}

int setpgid(int pid, int pgid) {
    return (int) syscall(SYS_SETPGID, pid, pgid, 0, 0, 0);
}

int getpgid(int pid) {
    return (int) syscall(SYS_GETPGID, pid, 0, 0, 0, 0);
}

int getpgrp() {
    return getpgid(0);
}

int getsid(int pid) {
    return (int) syscall(SYS_GETSID, pid, 0, 0, 0, 0);
}

/*
 * A key from a terminal in raw mode (see tty_raw): a character (a Unicode code
 * point, decoded from UTF-8) or a KEY_* code ('\n' for Enter, '\b' for
 * Backspace, 3 for Ctrl+C, KEY_UP...), the escape sequences of the arrows and
 * editing keys decoded. 0 after timeout_ms (-1: wait), -1 on an error or the end
 * of the input (errno 0)
 */
static int tty_byte(int fd, int timeout_ms) {
    struct pollfd pf = {fd, POLLIN, 0};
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

/*
 * The rest of a UTF-8 sequence that started with lead: the code point, or
 * U+FFFD for a broken sequence (a stray byte, a missing continuation byte)
 */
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
    while(need-- > 0) {
        // The bytes of one key come together: a short wait is enough
        int b = tty_byte(fd, 30);
        if(b < 0 || (b & 0xC0) != 0x80)
            return 0xFFFD;
        cp = cp << 6 | (b & 0x3F);
    }
    if(cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000))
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

/*
 * Raw mode for reading keys one at a time (no echo, no line editing, Ctrl+C is
 * a key), output still with NL -> CR NL. 0, or -1 if fd is not a terminal
 */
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

// The size of the terminal (TIOCGWINSZ): 0, or -1
int tty_size(int fd, int *cols, int *rows) {
    struct winsize ws;
    if(ioctl(fd, TIOCGWINSZ, &ws) < 0 || ws.ws_col == 0 || ws.ws_row == 0)
        return -1;
    *cols = ws.ws_col;
    *rows = ws.ws_row;
    return 0;
}
