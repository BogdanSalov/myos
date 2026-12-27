/*
 * Terminals: pseudo-terminals, programs on them, the console, the keymap and the screen of
 * terminal programs
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <pty.h>
#include <signal.h>
#include <input.h>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <keymap.h>
#include <vtscreen.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <myos.h>
#include "../common/test.h"

/*
 * Pseudo-terminals: line discipline, raw mode, sessions, signals, hangup
 */
static volatile int pty_got_int = 0, pty_got_winch = 0;
static void pty_on_int(int sig) {
    (void) sig;
    pty_got_int = 1;
}

static void pty_on_winch(int sig) {
    (void) sig;
    pty_got_winch = 1;
}

static void test_pty(void) {
    mx_memory_info_t s0, s1;
    mem_info(&s0);
    int m, s;
    char name[32], buf[128];
    check("openpty", openpty(&m, &s, name, NULL, NULL) == 0 && strncmp(name, "/dev/pts/", 9) == 0 &&
          isatty(s) && isatty(m) && dir_has("/dev/pts", name + 9, 0) && strcmp(ptsname(m), name) == 0);
    write(m, "ab", 2);
    check("pty: nothing to read before Enter", poll1(s, POLLIN, 0) == 0);
    write(m, "\r", 1);
    memset(buf, 0, sizeof(buf));
    check("pty: Enter (CR) gives the line with NL", poll1(s, POLLIN, 0) == POLLIN && read(s, buf, sizeof(buf)) == 3 &&
          strcmp(buf, "ab\n") == 0);
    check("pty: echo on the master (NL as CR NL)", (poll1(m, POLLIN, 0) & POLLIN) && drain(m, buf, sizeof(buf)) == 4 &&
          strcmp(buf, "ab\r\n") == 0);
    write(m, "xy\x7fz\n", 5);
    memset(buf, 0, sizeof(buf));
    check("pty: erase", read(s, buf, sizeof(buf)) == 3 && strcmp(buf, "xz\n") == 0);
    drain(m, buf, sizeof(buf));
    check("pty: erase echoes \\b \\b", strcmp(buf, "xy\b \bz\r\n") == 0);
    write(m, "junk\x15ok two\x17\n", 13);
    memset(buf, 0, sizeof(buf));
    check("pty: Ctrl+U, Ctrl+W", read(s, buf, sizeof(buf)) == 4 && strcmp(buf, "ok \n") == 0);
    write(m, "1\n2\n", 4);
    memset(buf, 0, sizeof(buf));
    check("pty: one line per read", read(s, buf, sizeof(buf)) == 2 && strcmp(buf, "1\n") == 0 &&
          read(s, buf, sizeof(buf)) == 2 && buf[0] == '2');
    write(m, "\x04", 1);
    check("pty: Ctrl+D on an empty line: end of the input", read(s, buf, sizeof(buf)) == 0);
    drain(m, buf, sizeof(buf));
    write(s, "hi\n", 3);
    check("pty: program output NL becomes CR NL", drain(m, buf, sizeof(buf)) == 4 && strcmp(buf, "hi\r\n") == 0);
    // Raw mode
    struct termios t, saved;
    check("tcgetattr", tcgetattr(s, &t) == 0 && (t.c_lflag & ICANON) && (t.c_lflag & ECHO) && t.c_cc[VINTR] == 3);
    saved = t;
    cfmakeraw(&t);
    check("tcsetattr raw", tcsetattr(s, TCSANOW, &t) == 0);
    write(m, "\r\x03q", 3);
    memset(buf, 0, sizeof(buf));
    check("raw: bytes as typed, no echo, no signal", read(s, buf, sizeof(buf)) == 3 && buf[0] == '\r' &&
          buf[1] == 3 && buf[2] == 'q' && poll1(m, POLLIN, 0) == 0);
    write(s, "a\n", 2);
    check("raw: no output processing", drain(m, buf, sizeof(buf)) == 2 && strcmp(buf, "a\n") == 0);
    static char big[6000], back[6000];
    for(int i = 0; i < (int) sizeof(big); i++)
        big[i] = 'a' + i % 26;
    long put = write(m, big, sizeof(big)), took = 0;
    int full = write(m, "x", 1) == -1 && errno == EAGAIN && !(poll1(m, POLLOUT, 0) & POLLOUT);
    while(took < put) {
        long k = read(s, back + took, sizeof(back) - took);
        if(k <= 0)
            break;
        took += k;
    }
    long rest = write(m, big + put, sizeof(big) - put);
    check("pty: a master write takes what fits, nothing is lost", put > 0 && put < (long) sizeof(big) && full &&
          took == put && rest == (long) sizeof(big) - put && read(s, back + took, sizeof(back) - took) == rest &&
          memcmp(big, back, sizeof(big)) == 0);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 2;
    tcsetattr(s, TCSANOW, &t);
    unsigned long t0 = ticks();
    long n = read(s, buf, 1);
    unsigned long dt = ticks() - t0;
    check("raw: VMIN 0, VTIME 2 gives 0 after 0.2 s", n == 0 && dt >= 180 && dt < 700);
    tcsetattr(s, TCSAFLUSH, &saved);
    struct winsize ws = { 30, 100, 0, 0 }, ws2;
    check("TIOCSWINSZ / TIOCGWINSZ", ioctl(m, TIOCSWINSZ, &ws) == 0 && ioctl(s, TIOCGWINSZ, &ws2) == 0 &&
          ws2.ws_row == 30 && ws2.ws_col == 100);
    check("setsid in a group leader: EPERM", setsid() == -1 && errno == EPERM);
    check("not our controlling terminal: tcgetpgrp ENOTTY", tcgetpgrp(s) == -1 && errno == ENOTTY);

    // A session on the terminal: Ctrl+C and a size change reach its group
    int ready[2];
    pipe(ready);
    int pid = fork();
    if(pid == 0) {
        if(setsid() != getpid() || getsid(0) != getpid() || getpgrp() != getpid())
            exit(1);
        int tf = open(name, O_RDWR);
        if(tf < 0)
            exit(2);
        if(tcgetpgrp(tf) != getpid() || tcgetsid(tf) != getpid())
            exit(3);
        signal(SIGINT, pty_on_int);
        signal(SIGWINCH, pty_on_winch);
        write(ready[1], "r", 1);
        for(int i = 0; i < 300 && !(pty_got_int && pty_got_winch); i++)
            msleep(10);
        exit(pty_got_int && pty_got_winch ? 0 : 4);
    }
    read(ready[0], buf, 1);
    check("pty: the session leader got it as its terminal", tcgetsid(m) == pid);
    ws.ws_col = 120;
    ioctl(m, TIOCSWINSZ, &ws);
    write(m, "\x03", 1);
    check("pty: Ctrl+C and SIGWINCH reach the foreground group", fork_wait(pid) == 0);
    close(ready[0]);
    close(ready[1]);
    drain(m, buf, sizeof(buf));
    check("pty: Ctrl+C echoes ^C", strcmp(buf, "^C\r\n") == 0);
    pid = fork();
    if(pid == 0)
        exit(setpgid(0, 0) == 0 && getpgrp() == getpid() ? 0 : 1);
    check("setpgid(0, 0)", fork_wait(pid) == 0);

    // Hangup: the master closes
    close(m);
    check("master closed: slave reads 0, writes EIO, POLLHUP", read(s, buf, 1) == 0 && write(s, "x", 1) == -1 &&
          errno == EIO && (poll1(s, POLLIN, 0) & POLLHUP));
    close(s);
    check("/dev/pts/N is gone", !dir_has("/dev/pts", name + 9, 0) && open(name, O_RDWR) == -1);
    openpty(&m, &s, name, NULL, NULL);
    write(s, "bye", 3);
    close(s);
    check("slave closed: master reads the rest, then EIO", drain(m, buf, sizeof(buf)) == 3 &&
          read(m, buf, 1) == -1 && errno == EIO && (poll1(m, POLLIN, 0) & POLLHUP));
    close(m);
    for(int i = 0; i < 20; i++) {
        openpty(&m, &s, NULL, NULL, NULL);
        write(m, "x\n", 2);
        close(m);
        close(s);
    }
    mem_settled(&s0, &s1);
    check("pty: open/close 20 times, nothing lost", nothing_lost(&s0, &s1));
}

static void test_pty_apps(void) {
    int m, s;
    char buf[2048];
    openpty(&m, &s, NULL, NULL, NULL);
    struct termios saved, now;
    check("tty_raw", tty_raw(s, &saved) == 0 && tcgetattr(s, &now) == 0 && !(now.c_lflag & (ICANON | ECHO | ISIG)) &&
          (now.c_oflag & ONLCR) && (saved.c_lflag & ICANON));
    write(m, "\x1b[A\x1bOH\x1b[3~\x1b[5~\r\x7f" "q", 17);
    int k1 = tty_readkey(s, 500), k2 = tty_readkey(s, 500), k3 = tty_readkey(s, 500), k4 = tty_readkey(s, 500);
    int k5 = tty_readkey(s, 500), k6 = tty_readkey(s, 500), k7 = tty_readkey(s, 500);
    check("tty_readkey: arrows, Home, Delete, PageUp, Enter, Backspace", k1 == KEY_UP && k2 == KEY_HOME &&
          k3 == KEY_DELETE && k4 == KEY_PGUP && k5 == '\n' && k6 == '\b' && k7 == 'q');
    // UTF-8 comes as code points (KEY_* are above Unicode); a broken sequence as U+FFFD
    write(m, "\xd0\xb6\xe2\x82\xb4\xf0\x9f\x99\x82\xd0" "a", 11);
    int u1 = tty_readkey(s, 500), u2 = tty_readkey(s, 500), u3 = tty_readkey(s, 500), u4 = tty_readkey(s, 500);
    check("tty_readkey: UTF-8 characters", u1 == 0x436 && u2 == 0x20B4 && u3 == 0x1F642 && u4 == 0xFFFD);
    write(m, "\x1b", 1);
    unsigned long t0 = ticks();
    int esc = tty_readkey(s, 500);
    int none = tty_readkey(s, 50);
    check("tty_readkey: a lone Esc, then the timeout", esc == 27 && none == 0 && ticks() - t0 < 400);
    check("tty_raw: no echo", drain(m, buf, sizeof(buf)) == 0);
    close(m);
    close(s);

    // spawn (SPAWN_FOREGROUND) moves the foreground group of the pty, tcsetpgrp back
    char name[32];
    openpty(&m, &s, name, NULL, NULL);
    close(s);
    int pid = fork();
    if(pid == 0) {
        setsid();
        int t = open(name, O_RDWR);
        int c = spawn("/system/bin/sleep", "0.3", SPAWN_FOREGROUND);
        int fg1 = tcgetpgrp(t);
        int status;
        waitpid(c, &status, 0);
        tcsetpgrp(t, getpgrp());
        exit(c > 0 && fg1 == c && tcgetpgrp(t) == getpgrp() ? 0 : 1);
    }
    check("pty: spawn in the foreground, tcsetpgrp back", fork_wait(pid) == 0);
    close(m);

    // sh in a terminal: a command, Ctrl+C of a command, Ctrl+D
    char *sh[] = {"/system/bin/sh", NULL};
    pid = run_on_pty(&m, sh);
    check("sh on a pty: the prompt", read_until(m, buf, sizeof(buf), "$ ", 10000));
    write(m, "echo pty-ok\r", 12);
    check("sh on a pty: echo of the line, the output", read_until(m, buf, sizeof(buf), "pty-ok\r\npty-ok\r\n", 3000) ||
          strstr(buf, "pty-ok\r\n"));
    read_until(m, buf, sizeof(buf), "$ ", 2000);
    // Ctrl+C once sleep (a dynamic program: it starts slower) has the terminal
    int sh_pgrp = tcgetpgrp(m);
    write(m, "sleep 20\r", 9);
    for(t0 = ticks(); ticks() - t0 < 3000 && tcgetpgrp(m) == sh_pgrp; )
        msleep(20);
    msleep(100);
    t0 = ticks();
    write(m, "\x03", 1);
    check("sh on a pty: Ctrl+C stops the command", read_until(m, buf, sizeof(buf), "$ ", 3000) &&
          strstr(buf, "^C") && ticks() - t0 < 2000);
    write(m, "\x04", 1);
    check("sh on a pty: Ctrl+D ends the shell", fork_wait(pid) == 0);
    close(m);

    // editor in a terminal: type, save, quit
    remove("/tmp/ed.txt");
    char *ed[] = {"/system/bin/editor", "/tmp/ed.txt", NULL};
    pid = run_on_pty(&m, ed);
    int alt = read_until(m, buf, sizeof(buf), "\x1b[?1049h", 10000);
    write(m, "abc\rdef\x1b[D\x7fX\x13", 13);
    static char screen[32768];      // every key redraws the screen
    int saved_ok = read_until(m, screen, sizeof(screen), "saved", 3000);
    write(m, "\x11", 1);
    unsigned long t1 = ticks();
    int code = -1, w;
    while((w = waitpid(pid, &code, WNOHANG)) == 0 && ticks() - t1 < 3000)
        msleep(20);
    if(w == 0) {
        kill(pid, SIGKILL);     // don't hang the test
        fork_wait(pid);
        code = -1;
    }
    FILE *f = fopen("/tmp/ed.txt", "r");
    char text[32] = {0};
    if(f) {
        fread(text, 1, sizeof(text) - 1, f);
        fclose(f);
    }
    check("editor on a pty: typed, saved, quit", alt && saved_ok && code == 0 && strcmp(text, "abc\ndXf\n") == 0);
    remove("/tmp/ed.txt");
    close(m);
}

/*
 * The system console and the termios calls: /dev/console (ttyS0), TIOCCONS,
 * tcdrain / tcflush / tcflow, UTF-8 in the line discipline
 */
static void test_console(void) {
    check("/dev/console and /dev/ttyS0 exist", dir_has("/dev", "console", 0) && dir_has("/dev", "ttyS0", 0));
    int c = open("/dev/console", O_RDWR);
    struct termios t;
    check("/dev/console is a terminal", c >= 0 && isatty(c) && tcgetattr(c, &t) == 0);
    char buf[256];
    int m, s;
    if(openpty(&m, &s, NULL, NULL, NULL) < 0) {
        check("openpty for the console tests", 0);
        return;
    }
    // TIOCCONS: what is written to /dev/console goes to the pty
    check("TIOCCONS: not on the master", ioctl(m, TIOCCONS, NULL) == -1 && errno == EINVAL);
    // (our own output goes to /dev/console too: checked once it is back)
    int on = ioctl(s, TIOCCONS, NULL) == 0;
    write(c, "cons-x\n", 7);
    int reached = drain(m, buf, sizeof(buf)) == 8 && strstr(buf, "cons-x\r\n");
    int off = ioctl(s, TIOCCONS, NULL) == 0;
    check("TIOCCONS on the slave", on);
    check("TIOCCONS: /dev/console writes reach the pty", reached);
    check("TIOCCONS again: back to the serial line", off);
    drain(m, buf, sizeof(buf));
    write(c, "ttytest: console\n", 17);
    check("TIOCCONS off: nothing on the pty", drain(m, buf, sizeof(buf)) == 0);
    ioctl(s, TIOCCONS, NULL);
    close(s);       // the redirect goes with the terminal
    close(m);
    write(c, "", 0);
    check("TIOCCONS: a closed terminal: the serial line again", write(c, "ttytest: back\n", 14) == 14);
    close(c);

    openpty(&m, &s, NULL, NULL, NULL);
    // tcflush: the input typed and not read is gone
    write(m, "abc\n", 4);
    check("tcflush(TCIFLUSH)", tcflush(s, TCIFLUSH) == 0 && poll1(s, POLLIN, 0) == 0);
    drain(m, buf, sizeof(buf));     // the echo
    // tcflow: output stopped, then started again
    check("tcflow(TCOOFF)", tcflow(s, TCOOFF) == 0 && write(s, "x", 1) == 1 && poll1(m, POLLIN, 0) == 0);
    int q = -1;
    check("TIOCOUTQ counts the stopped output", ioctl(s, TIOCOUTQ, &q) == 0 && q == 1);
    check("tcflow(TCOON)", tcflow(s, TCOON) == 0 && (poll1(m, POLLIN, 100) & POLLIN) &&
          drain(m, buf, sizeof(buf)) == 1 && buf[0] == 'x');
    check("tcdrain, tcsendbreak", tcdrain(s) == 0 && tcsendbreak(s, 0) == 0);
    // UTF-8: one erase takes the whole character
    write(m, "a\xc3\xa9\x7f\n", 5);
    long n = read(s, buf, sizeof(buf));
    check("line editing: erase of a UTF-8 character", n == 2 && buf[0] == 'a' && buf[1] == '\n');
    drain(m, buf, sizeof(buf));
    close(s);
    close(m);
}

static void vt_puts(vtscreen_t *vt, const char *text) {
    vt_feed(vt, text, strlen(text));
}

static void vt_reply(void *ctx, const char *s, int n) {
    char *out = ctx;
    memcpy(out, s, n);
    out[n] = 0;
}

/*
 * The keymap (keys to characters) and the terminal screen
 * shared by term and consoled (UTF-8, scrollback)
 */
static void test_keys_screen(void) {
    keymap_t km;
    memset(&km, 0, sizeof(km));
    check("keymap: a, A, Ctrl+A", keymap_char(&km, KC_A) == 'a' && keymap_char_mods(KC_A, INPUT_MOD_SHIFT, 0) == 'A' &&
          keymap_char_mods(KC_A, INPUT_MOD_CTRL, 0) == 1 && keymap_char_mods(KC_1, INPUT_MOD_SHIFT, 0) == '!');
    keymap_update(&km, KC_CAPSLOCK, 1);
    keymap_update(&km, KC_CAPSLOCK, 0);
    int caps = keymap_char(&km, KC_A) == 'A' && keymap_char(&km, KC_1) == '1';
    keymap_update(&km, KC_LEFTSHIFT, 1);
    check("keymap: Caps Lock, Shift", caps && keymap_char(&km, KC_A) == 'a' && km.mods == INPUT_MOD_SHIFT);
    keymap_update(&km, KC_LEFTSHIFT, 0);
    check("keymap: keys without a character", keymap_char(&km, KC_UP) == KEY_UP && keymap_char(&km, KC_ENTER) == '\n' &&
          keymap_char(&km, KC_LEFTSHIFT) == 0);
    char b[8];
    int n1 = keymap_bytes_mods(KC_UP, 0, 0, b);
    int up = n1 == 3 && memcmp(b, "\x1b[A", 3) == 0;
    int n2 = keymap_bytes_mods(KC_X, INPUT_MOD_ALT, 0, b);
    int alt = n2 == 2 && b[0] == 27 && b[1] == 'x';
    int n3 = keymap_bytes_mods(KC_F1, 0, 0, b);
    int f1 = n3 == 3 && memcmp(b, "\x1bOP", 3) == 0;
    check("keymap: terminal bytes (arrows, Alt, F1, Enter, Backspace)", up && alt && f1 &&
          keymap_bytes_mods(KC_ENTER, 0, 0, b) == 1 && b[0] == '\r' &&
          keymap_bytes_mods(KC_BACKSPACE, 0, 0, b) == 1 && b[0] == 0x7f &&
          keymap_bytes(&km, KC_A, 0, b) == 0);

    // Layouts: us,ua switched by Alt+Shift (on release, alone), AltGr, Num Lock
    memset(&km, 0, sizeof(km));
    int set = keymap_set(&km, "layouts", "us,ua") == 0 && keymap_set(&km, "toggle", "alt_shift") == 0 &&
              keymap_set(&km, "numlock", "on") == 0 && keymap_set(&km, "layouts", "xx") < 0;
    km.changed = 0;
    keymap_update(&km, KC_LEFTSHIFT, 1);
    keymap_update(&km, KC_SEMICOLON, 1);
    int colon = keymap_char(&km, KC_SEMICOLON) == ':';
    keymap_update(&km, KC_SEMICOLON, 0);
    keymap_update(&km, KC_LEFTSHIFT, 0);
    keymap_update(&km, KC_LEFTALT, 1);
    keymap_update(&km, KC_LEFTSHIFT, 1);
    int still = km.group == 0;
    keymap_update(&km, KC_LEFTSHIFT, 0);
    keymap_update(&km, KC_LEFTALT, 0);
    check("keymap: layouts, Alt+Shift switches on release", set && colon && still && km.group == 1 && km.changed &&
          strcmp(keymap_group_label(&km, 1), "UA") == 0);
    keymap_update(&km, KC_LEFTSHIFT, 1);
    int ua = keymap_char(&km, KC_6) == ':' && keymap_char(&km, KC_SEMICOLON) == 0x416 &&     // Ж
             keymap_char(&km, KC_SLASH) == ',';
    keymap_update(&km, KC_LEFTSHIFT, 0);
    keymap_update(&km, KC_CAPSLOCK, 1);
    keymap_update(&km, KC_CAPSLOCK, 0);
    ua = ua && keymap_char(&km, KC_BACKSLASH) == 0x490 && keymap_char(&km, KC_GRAVE) == '\'';   // Ґ, '
    keymap_update(&km, KC_CAPSLOCK, 1);
    keymap_update(&km, KC_CAPSLOCK, 0);
    keymap_update(&km, KC_LEFTCTRL, 1);
    ua = ua && keymap_char(&km, KC_C) == 3;     // Ctrl+C is the Latin key's
    keymap_update(&km, KC_LEFTCTRL, 0);
    keymap_update(&km, KC_RIGHTALT, 1);
    int altgr = km.altgr && !(km.mods & INPUT_MOD_ALT) && keymap_char(&km, KC_3) == 0xA7;   // §
    keymap_update(&km, KC_RIGHTALT, 0);
    int nb = keymap_bytes(&km, KC_SEMICOLON, 1, b);
    check("keymap: Ukrainian, Caps Lock on Cyrillic, Ctrl, AltGr, UTF-8 bytes", ua && altgr &&
          nb == 2 && memcmp(b, "\xd0\xb6", 2) == 0);
    keymap_update(&km, KC_LEFTALT, 1);
    keymap_update(&km, KC_LEFTSHIFT, 1);
    keymap_update(&km, KC_T, 1);                // a shortcut: no switch
    keymap_update(&km, KC_T, 0);
    keymap_update(&km, KC_LEFTSHIFT, 0);
    keymap_update(&km, KC_LEFTALT, 0);
    int kp = keymap_char(&km, KC_KP7) == '7' && keymap_char(&km, KC_KPDOT) == '.';
    keymap_update(&km, KC_NUMLOCK, 1);
    keymap_update(&km, KC_NUMLOCK, 0);
    check("keymap: Alt+Shift+key keeps the layout, Num Lock", km.group == 1 && kp &&
          keymap_char(&km, KC_KP7) == KEY_HOME && keymap_char(&km, KC_102ND) == '/' &&
          keymap_is_text(0x436) && !keymap_is_text(KEY_UP) && !keymap_is_text(0x85));

    int len;
    char enc[4];
    check("utf8: decode, encode, bad bytes", utf8_decode("\xc3\xa9", 2, &len) == 0xE9 && len == 2 &&
          utf8_decode("\xe2\x82\xac", 3, &len) == 0x20AC && len == 3 &&
          utf8_decode("\xc3(", 2, &len) == 0xFFFD && len == 1 &&
          utf8_decode("\xc0\xaf", 2, &len) == 0xFFFD && utf8_encode(0x20AC, enc) == 3 &&
          memcmp(enc, "\xe2\x82\xac", 3) == 0);

    vtscreen_t vt;
    char answer[32] = "";
    if(vt_init(&vt, 10, 3, 100) < 0) {
        check("vtscreen: init", 0);
        return;
    }
    vt.reply = vt_reply;
    vt.ctx = answer;
    vt_puts(&vt, "h\xc3\xa9llo \xe2\x82");
    vt_puts(&vt, "\xac!");       // a character cut between two reads
    check("vtscreen: UTF-8 to code points", vt_cell(&vt, 0, 0).ch == 'h' && vt_cell(&vt, 1, 0).ch == 0xE9 &&
          vt_cell(&vt, 2, 0).ch == 'l' && vt_cell(&vt, 6, 0).ch == 0x20AC && vt_cell(&vt, 7, 0).ch == '!' &&
          vt.cx == 8);
    vt_puts(&vt, "\x80x");
    check("vtscreen: a bad byte is U+FFFD", vt_cell(&vt, 8, 0).ch == 0xFFFD && vt_cell(&vt, 9, 0).ch == 'x');
    vt_puts(&vt, "\r\n\x1b[31mred\x1b[0m\r\nthree\r\nfour");
    check("vtscreen: colors, scrolled into the scrollback", vt.hist_len == 1 && vt_cell(&vt, 0, 0).ch == 'r' &&
          vt_cell(&vt, 0, 0).fg == 1 && vt_cell(&vt, 0, 2).ch == 'f');
    vt_scroll_view(&vt, 5);
    check("vtscreen: looking back", vt.view == 1 && vt_cell(&vt, 0, 0).ch == 'h' && vt_cell(&vt, 0, 1).ch == 'r' &&
          !vt_is_cursor(&vt, vt.cx, vt.cy));
    vt_set_view(&vt, 0);
    vt_puts(&vt, "\x1b[?1049h\x1b[2J\r\n\r\n\r\n\r\n\x1b[?1049l");
    check("vtscreen: the alternate screen keeps no history", vt.hist_len == 1 && vt_cell(&vt, 0, 2).ch == 'f');
    vt_puts(&vt, "\x1b[6n");
    check("vtscreen: cursor position report", strcmp(answer, "\x1b[3;5R") == 0);
    vt_puts(&vt, "\x1b[38;5;196mX");
    check("vtscreen: 256 colors to 16", vt_cell(&vt, 4, 2).fg == 9);
    check("vtscreen: resize keeps the bottom", vt_resize(&vt, 6, 2) == 0 && vt_cell(&vt, 0, 1).ch == 'f' &&
          vt.cols == 6 && vt.rows == 2);
    vt_free(&vt);
}

const test_group_t test_groups[] = {
    { "pty", test_pty, 1 },
    { "apps", test_pty_apps, 0 },
    { "console", test_console, 0 },
    { "screen", test_keys_screen, 0 },
    { 0 }
};

const test_mode_t test_modes[] = {
    { 0 }
};
