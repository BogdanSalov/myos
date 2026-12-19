#ifndef TERMIOS_H
#define TERMIOS_H

#include <types.h>

/*
 * Terminal settings (the values of Linux), for every terminal of the kernel's
 * tty layer (kernel/fs/tty.c): the pseudo-terminals /dev/pts/N (kernel/fs/pty.c) and the
 * serial line /dev/ttyS0 (= /dev/console unless redirected with TIOCCONS).
 */

typedef unsigned int tcflag_t;
typedef unsigned char cc_t;
typedef unsigned int speed_t;

#define NCCS 32

struct termios {
    tcflag_t c_iflag;       // input: ICRNL...
    tcflag_t c_oflag;       // output: OPOST, ONLCR
    tcflag_t c_cflag;       // CS8 | CREAD (kept, nothing to set on a pty)
    tcflag_t c_lflag;       // ICANON, ECHO, ISIG...
    cc_t c_line;
    cc_t c_cc[NCCS];
    speed_t c_ispeed, c_ospeed;
};

// c_cc
#define VINTR       0       // Ctrl+C: SIGINT to the foreground group (ISIG)
#define VQUIT       1       // Ctrl+\: SIGQUIT
#define VERASE      2       // DEL (127): erase a character (ICANON)
#define VKILL       3       // Ctrl+U: erase the line
#define VEOF        4       // Ctrl+D: end of the input
#define VTIME       5       // without ICANON: timeout in 0.1 s
#define VMIN        6       // without ICANON: wait for at least 1 byte if > 0
#define VSUSP       10
#define VEOL        11
#define VWERASE     14      // Ctrl+W: erase a word

// c_iflag
#define BRKINT      0000002
#define ISTRIP      0000040
#define INLCR       0000100
#define IGNCR       0000200
#define ICRNL       0000400     // CR (Enter of many terminals) becomes NL
#define IXON        0002000

// c_oflag
#define OPOST       0000001
#define ONLCR       0000004     // NL is written as CR NL

// c_cflag
#define CSIZE       0000060
#define CS8         0000060
#define CREAD       0000200
#define B38400      0000017

// c_lflag
#define ISIG        0000001
#define ICANON      0000002     // line editing: read gets whole lines
#define ECHO        0000010
#define ECHOE       0000020     // erase shows as "\b \b"
#define ECHOK       0000040
#define ECHONL      0000100
#define NOFLSH      0000200
#define TOSTOP      0000400
#define ECHOCTL     0001000     // control characters echo as ^X
#define IEXTEN      0100000

// tcflow
#define TCOOFF      0
#define TCOON       1
#define TCIOFF      2
#define TCION       3

// tcflush
#define TCIFLUSH    0
#define TCOFLUSH    1
#define TCIOFLUSH   2

// tcsetattr
#define TCSANOW     0
#define TCSADRAIN   1
#define TCSAFLUSH   2           // also drops the input not read yet

struct winsize {
    unsigned short ws_row, ws_col;
    unsigned short ws_xpixel, ws_ypixel;
};

// ioctl requests (Linux numbers)
#define TCGETS      0x5401
#define TCSETS      0x5402
#define TCSETSW     0x5403
#define TCSETSF     0x5404
#define TCSBRK      0x5409      // arg != 0: wait until the output is sent (tcdrain)
#define TCXONC      0x540A      // tcflow: TCOOFF, TCOON, TCIOFF, TCION
#define TCFLSH      0x540B      // tcflush: TCIFLUSH, TCOFLUSH, TCIOFLUSH
#define TIOCSCTTY   0x540E      // make it the controlling terminal (session leader)
#define TIOCGPGRP   0x540F
#define TIOCSPGRP   0x5410
#define TIOCOUTQ    0x5411      // bytes of output not sent yet
#define TIOCGWINSZ  0x5413
#define TIOCSWINSZ  0x5414      // the foreground group gets SIGWINCH
#define FIONREAD    0x541B
#define TIOCCONS    0x541D      // writes to /dev/console go to this terminal
#define TIOCNOTTY   0x5422
#define TIOCGSID    0x5429
#define TIOCGPTN    0x80045430  // master: the number N of /dev/pts/N
#define TIOCSPTLCK  0x40045431  // master: (un)lock the slave; slaves are never locked here
#define TIOCGPTLCK  0x80045439  // master: lock state, always 0

#ifndef __MYOS_KERNEL__
int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int when, const struct termios *t);
void cfmakeraw(struct termios *t);  // no line editing, echo, signals, CR/NL changes
int tcgetpgrp(int fd);
int tcsetpgrp(int fd, int pgid);
int tcgetsid(int fd);
int tcdrain(int fd);                // waits until the output was read / sent
int tcflush(int fd, int queue);     // TCIFLUSH, TCOFLUSH, TCIOFLUSH
int tcflow(int fd, int action);     // TCOOFF, TCOON, TCIOFF, TCION
int tcsendbreak(int fd, int duration);  // nothing to send on these terminals
// Pseudo-terminals: the master is the terminal emulator's end
int posix_openpt(int flags);        // opens /dev/ptmx (flags: O_RDWR | O_NOCTTY...)
int grantpt(int fd);                // nothing to do (always 0)
int unlockpt(int fd);               // nothing to do (always 0)
char *ptsname(int fd);              // "/dev/pts/N" (static buffer)
int ptsname_r(int fd, char *buf, size_t len);
// Both ends at once; t and ws may be NULL. name gets the slave's path if not NULL
int openpty(int *master, int *slave, char *name, const struct termios *t, const struct winsize *ws);

// MyOS helpers for programs that read keys (sh, editor): raw mode keeping
// NL -> CR NL on output, a key decoded to a character or a KEY_* code (unistd.h;
// 0 after the timeout, -1 at the end of the input), the window size
int tty_raw(int fd, struct termios *saved);
int tty_readkey(int fd, int timeout_ms);
int tty_size(int fd, int *cols, int *rows);
#endif

#endif
