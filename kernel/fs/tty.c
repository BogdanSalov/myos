/*
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

/*
 * The terminal core: every terminal (pty slaves, ttyS0, /dev/console, /dev/tty)
 * goes through the same line discipline, set with termios (kernel/include/shared/termios.h):
 *  - input (typed -> programs): ICRNL, ISIG (Ctrl+C sends SIGINT to the
 *    foreground process group, Ctrl+\ SIGQUIT), ICANON (line editing: erase,
 *    Ctrl+W, Ctrl+U, Ctrl+D; a read gets at most one line) or raw input with
 *    VMIN / VTIME, ECHO (with ECHOE, ECHOCTL: "^C")
 *  - output (programs -> device): OPOST + ONLCR (NL becomes CR NL)
 *
 * Sessions: a session leader (setsid) that opens a terminal with no controlling
 * terminal gets it as its controlling terminal (or with TIOCSCTTY), and its
 * group is the foreground one. tcsetpgrp moves the foreground to another group
 * of the session. TIOCSWINSZ sends SIGWINCH to the foreground group. A hangup
 * (pty master closed, the session leader ended) sends SIGHUP to the foreground
 * group; then reads give 0 and writes EIO.
 *
 * A process of the session that is not in the foreground group gets EIO when
 * it reads its terminal (there is no job control stop: no SIGTTIN).
 *
 * The slots are never freed (only reused with a new generation): the foreground
 * group can be read without the lock (procfs, under the scheduler lock).
 * One spinlock for all terminals; each has its own wait queue and signal sources.
 */

#include <fs/tty.h>
#include <drivers/serial.h>
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <fs/pty.h>
#include <mm/kheap.h>
#include <mm/memory.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/signal.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/poll.h>
#include <shared/termios.h>
#include <proc/subject.h>

static tty_t tty_store[TTY_MAX];   // never freed: fg_pgid is read without the lock
static tty_t *ttys[TTY_MAX];        // NULL: never used
static uint32_t next_gen = 1;
static spinlock_t tty_lock = SPINLOCK_INIT("tty");
static tty_t *console_redirect;     // TIOCCONS
static uint32_t console_redirect_gen;

/*
 * After a change (no lock held): what may be ready now for the programs of the
 * terminal and for its device side (the pty master)
 */
static void tty_wake(tty_t *t, uint32_t programs, uint32_t device) {
    waitq_wake(&t->wq);
    if(programs)
        sigsrc_notify(&t->src, programs);
    if(device)
        sigsrc_notify(&t->dev_src, device);
}

static void tty_changed(tty_t *t) {
    tty_wake(t, SIG_ANY, SIG_ANY);
}

void tty_lock_all(uint64_t *flags) {
    *flags = spin_lock_irqsave(&tty_lock);
}

void tty_unlock_all(uint64_t flags) {
    spin_unlock_irqrestore(&tty_lock, flags);
}

/* ------------------------------------------------------------------------- */
/* Queues and the line discipline (tty_lock held)                            */
/* ------------------------------------------------------------------------- */

static int q_room(tty_queue_t *q) {
    return TTY_BUF - q->count;
}

static int q_put(tty_queue_t *q, uint8_t c) {
    if(q->count >= TTY_BUF)
        return 0;
    q->b[(q->head + q->count) % TTY_BUF] = c;
    q->count++;
    return 1;
}

static uint8_t q_get(tty_queue_t *q) {
    uint8_t c = q->b[q->head];
    q->head = (q->head + 1) % TTY_BUF;
    q->count--;
    return c;
}

int tty_out_get(tty_t *t, uint8_t *c) {
    if(t->out.count == 0 || t->stopped)
        return 0;
    *c = q_get(&t->out);
    return 1;
}

static void kick(tty_t *t) {
    if(t->drv && t->drv->output && !t->stopped)
        t->drv->output(t);
}

// A character to the device, with the output processing
static void out_char(tty_t *t, uint8_t c) {
    if((t->tio.c_oflag & OPOST) && (t->tio.c_oflag & ONLCR) && c == '\n') {
        if(q_room(&t->out) < 2)
            return;
        q_put(&t->out, '\r');
    }
    q_put(&t->out, c);
}

static void echo_char(tty_t *t, uint8_t c) {
    tcflag_t l = t->tio.c_lflag;
    if(!(l & ECHO)) {
        if((l & ECHONL) && (l & ICANON) && c == '\n')
            out_char(t, c);
        return;
    }
    if((l & ECHOCTL) && ((c < 32 && c != '\n' && c != '\t') || c == 127)) {
        out_char(t, '^');
        out_char(t, c == 127 ? '?' : c + 64);
        return;
    }
    out_char(t, c);
}

// The last character of the line (a whole UTF-8 sequence) and its echo
static void erase_one(tty_t *t) {
    if(t->line_len == 0)
        return;
    uint8_t c = t->line[--t->line_len];
    // A UTF-8 character is one column: drop its continuation bytes too
    while(t->line_len > 0 && (c & 0xC0) == 0x80)
        c = t->line[--t->line_len];
    if((t->tio.c_lflag & ECHO) && (t->tio.c_lflag & ECHOE)) {
        int width = ((t->tio.c_lflag & ECHOCTL) && (c < 32 || c == 127) && c != '\t') ? 2 : 1;
        for(int i = 0; i < width; i++) {
            out_char(t, '\b');
            out_char(t, ' ');
            out_char(t, '\b');
        }
    }
}

static void commit_line(tty_t *t) {
    for(int i = 0; i < t->line_len; i++)
        if(!q_put(&t->in, t->line[i]))
            break;
    t->line_len = 0;
}

/**
 * One typed character. Returns a signal for the foreground group (0: none)
 */
static int input_char(tty_t *t, uint8_t c) {
    struct termios *tio = &t->tio;
    if(tio->c_iflag & ISTRIP)
        c &= 0x7F;
    if(c == '\r') {
        if(tio->c_iflag & IGNCR)
            return 0;
        if(tio->c_iflag & ICRNL)
            c = '\n';
    } else if(c == '\n' && (tio->c_iflag & INLCR)) {
        c = '\r';
    }
    if(tio->c_lflag & ISIG) {
        int sig = (c == tio->c_cc[VINTR]) ? SIGINT : (c == tio->c_cc[VQUIT]) ? SIGQUIT : 0;
        if(sig && c != 0) {
            if(!(tio->c_lflag & NOFLSH)) {
                t->in.count = 0;
                t->line_len = 0;
                t->eof = 0;
            }
            echo_char(t, c);
            if(tio->c_lflag & ECHO)
                out_char(t, '\n');
            return sig;
        }
    }
    if(tio->c_lflag & ICANON) {
        if(c == tio->c_cc[VERASE] || c == '\b' || c == 127) {
            erase_one(t);
            return 0;
        }
        if(c == tio->c_cc[VWERASE] && (tio->c_lflag & IEXTEN)) {
            while(t->line_len > 0 && t->line[t->line_len - 1] == ' ')
                erase_one(t);
            while(t->line_len > 0 && t->line[t->line_len - 1] != ' ')
                erase_one(t);
            return 0;
        }
        if(c == tio->c_cc[VKILL]) {
            while(t->line_len > 0)
                erase_one(t);
            return 0;
        }
        if(c == tio->c_cc[VEOF]) {
            if(t->line_len == 0)
                t->eof = 1;
            else
                commit_line(t);     // the line so far, without a newline
            return 0;
        }
        if(c == '\n' || (tio->c_cc[VEOL] && c == tio->c_cc[VEOL])) {
            if(q_room(&t->in) > t->line_len) {
                commit_line(t);
                q_put(&t->in, c);
            } else {
                t->line_len = 0;    // no room: the line is lost
            }
            echo_char(t, c);
            return 0;
        }
        if(t->line_len < TTY_LINE - 2) {
            t->line[t->line_len++] = c;
            echo_char(t, c);
        }
        return 0;
    }
    if(q_put(&t->in, c))
        echo_char(t, c);
    return 0;
}

// Whether there is room for c now: a full queue would lose it. A line longer than
// TTY_LINE never fits: its end is dropped as before, waiting wouldn't help
static int input_fits(tty_t *t, uint8_t c) {
    struct termios *tio = &t->tio;
    if((tio->c_lflag & ISIG) && c != 0 && (c == tio->c_cc[VINTR] || c == tio->c_cc[VQUIT]))
        return 1;
    if(!(tio->c_lflag & ICANON))
        return q_room(&t->in) > 0;
    if(c == '\n' || c == '\r' || c == tio->c_cc[VEOF] || (tio->c_cc[VEOL] && c == tio->c_cc[VEOL]))
        return q_room(&t->in) > t->line_len;
    return 1;
}

static void default_termios(struct termios *t) {
    memset(t, 0, sizeof(*t));
    t->c_iflag = ICRNL;
    t->c_oflag = OPOST | ONLCR;
    t->c_cflag = CS8 | CREAD | B38400;
    t->c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | IEXTEN;
    t->c_cc[VINTR] = 3;
    t->c_cc[VQUIT] = 28;
    t->c_cc[VERASE] = 127;
    t->c_cc[VKILL] = 21;
    t->c_cc[VEOF] = 4;
    t->c_cc[VTIME] = 0;
    t->c_cc[VMIN] = 1;
    t->c_cc[VSUSP] = 26;
    t->c_cc[VWERASE] = 23;
    t->c_ispeed = t->c_ospeed = B38400;
}

/* ------------------------------------------------------------------------- */
/* Slots                                                                     */
/* ------------------------------------------------------------------------- */

tty_t *tty_create(int first, int last, const tty_driver_t *drv, void *priv) {
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    for(int i = first; i <= last && i < TTY_MAX; i++) {
        if(ttys[i] && ttys[i]->used)
            continue;
        tty_t *t = ttys[i] = &tty_store[i];
        // Not the queue and the sources: a waker of the last use may still be there
        memset(t, 0, __builtin_offsetof(tty_t, wq));
        t->index = i;
        t->gen = next_gen++;
        t->used = 1;
        t->drv = drv;
        t->priv = priv;
        default_termios(&t->tio);
        t->ws.ws_row = 24;
        t->ws.ws_col = 80;
        spin_unlock_irqrestore(&tty_lock, flags);
        tty_changed(t);
        return t;
    }
    spin_unlock_irqrestore(&tty_lock, flags);
    return NULL;
}

void tty_release(tty_t *t) {
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    t->used = 0;
    t->gen = next_gen++;    // controlling terminals pointing at it are gone
    t->sid = 0;
    t->fg_pgid = 0;
    if(console_redirect == t)
        console_redirect = NULL;
    spin_unlock_irqrestore(&tty_lock, flags);
    tty_changed(t);
}

tty_t *tty_get(int index) {
    if(index < 0 || index >= TTY_MAX)
        return NULL;
    tty_t *t = ttys[index];
    return (t && t->used) ? t : NULL;
}

/* ------------------------------------------------------------------------- */
/* Sessions                                                                  */
/* ------------------------------------------------------------------------- */

static int pid_of(process_t *p) {
    return p->thread_list ? p->thread_list->pid : 0;
}

// The controlling terminal of p, if it still exists (tty_lock held)
static tty_t *ctty_of(process_t *p) {
    if(p == NULL || p->ctty <= 0 || p->ctty > TTY_MAX)
        return NULL;
    tty_t *t = ttys[p->ctty - 1];
    return (t && t->used && t->gen == p->ctty_gen) ? t : NULL;
}

int tty_is_ctty(process_t *p, tty_t *t) {
    return ctty_of(p) == t;
}

// A live process of group pgid in session sid
static int group_in_session(int pgid, int sid) {
    int found = 0;
    uint64_t flags = sched_lock_irqsave();
    process_t *q = get_cur_proc();
    int n = get_nproc();
    for(int i = 0; q && i < n && !found; i++, q = q->next)
        if(q->pgid == pgid && q->sid == sid && q->state != PROC_STOPPED)
            found = 1;
    sched_unlock_irqrestore(flags);
    return found;
}

static void set_ctty(process_t *p, tty_t *t) {
    t->sid = p->sid;
    t->fg_pgid = p->pgid;
    p->ctty = t->index + 1;
    p->ctty_gen = t->gen;
}

/*
 * spawn with SPAWN_FOREGROUND moves the foreground group of the caller's
 * terminal to the child (if the caller had it, with only_if_fg)
 */
int tty_set_fg(process_t *me, int pgid, int only_if_fg) {
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    tty_t *t = ctty_of(me);
    if(t && t->sid == me->sid && (!only_if_fg || t->fg_pgid == me->pgid))
        t->fg_pgid = pgid;
    spin_unlock_irqrestore(&tty_lock, flags);
    return t != NULL;
}

int tty_ctty_index(process_t *p) {
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    tty_t *t = ctty_of(p);
    int n = t ? t->index : -1;
    spin_unlock_irqrestore(&tty_lock, flags);
    return n;
}

// Without the lock (the slots are never freed): procfs reads it under the scheduler lock
int tty_is_fg(process_t *p) {
    if(p == NULL || p->ctty <= 0 || p->ctty > TTY_MAX)
        return 0;
    tty_t *t = ttys[p->ctty - 1];
    return t && t->used && t->gen == p->ctty_gen && t->fg_pgid == p->pgid;
}

// The same for the slot index of p's terminal (-1: none)
int tty_ctty_peek(process_t *p) {
    if(p == NULL || p->ctty <= 0 || p->ctty > TTY_MAX)
        return -1;
    tty_t *t = ttys[p->ctty - 1];
    return (t && t->used && t->gen == p->ctty_gen) ? t->index : -1;
}

void tty_make_ctty(process_t *p, tty_t *t) {
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    if(t->used && t->sid == 0)
        set_ctty(p, t);
    spin_unlock_irqrestore(&tty_lock, flags);
}

/*
 * A process ended (or is removed): if it led the session of its terminal, the
 * terminal is free again and the foreground group gets SIGHUP
 */
void tty_session_end(process_t *p) {
    int hup = 0;
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    tty_t *t = ctty_of(p);
    if(t && p->sid == pid_of(p) && t->sid == p->sid) {
        hup = t->fg_pgid;
        t->sid = 0;
        t->fg_pgid = 0;
    }
    if(p->sid == pid_of(p))
        p->ctty = 0;
    spin_unlock_irqrestore(&tty_lock, flags);
    if(hup > 0 && hup != p->pgid)
        proc_signal_pid(-hup, SIGHUP);
}

/* ------------------------------------------------------------------------- */
/* The terminal side                                                         */
/* ------------------------------------------------------------------------- */

int tty_open(tty_t *t, vfile_t *f) {
    process_t *me = get_cur_proc();
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    if(!t->used || t->hungup) {
        spin_unlock_irqrestore(&tty_lock, flags);
        return -EIO;
    }
    t->opens++;
    t->opened = 1;
    // A session leader without a terminal gets this one (unless O_NOCTTY)
    if(me && !(f && (f->mode & VFS_NOCTTY)) && !proc_is_kernel(me) && me->sid != 0 && me->sid == pid_of(me) && ctty_of(me) == NULL &&
       t->sid == 0)
        set_ctty(me, t);
    spin_unlock_irqrestore(&tty_lock, flags);
    tty_changed(t);
    return 0;
}

void tty_close(tty_t *t) {
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    int last = --t->opens == 0;
    spin_unlock_irqrestore(&tty_lock, flags);
    tty_changed(t);
    if(last && t->drv && t->drv->closed)
        t->drv->closed(t);
}

// A program of the session that is not in the foreground (tty_lock held)
static int background(tty_t *t, process_t *me) {
    return me && !proc_is_kernel(me) && ctty_of(me) == t && t->fg_pgid > 0 && me->pgid != t->fg_pgid;
}

int64_t tty_read(tty_t *t, vfile_t *f, void *buf, uint64_t n) {
    process_t *me = get_cur_proc();
    if(n == 0)
        return 0;
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    uint64_t deadline = 0;
    while(1) {
        if(t->hungup || !t->used) {
            spin_unlock_irqrestore(&tty_lock, flags);
            return 0;
        }
        if(background(t, me)) {
            spin_unlock_irqrestore(&tty_lock, flags);
            return -EIO;
        }
        int canon = t->tio.c_lflag & ICANON;
        if(t->in.count > 0) {
            uint64_t k = 0;
            while(k < n && t->in.count) {
                uint8_t c = q_get(&t->in);
                ((uint8_t *) buf)[k++] = c;
                if(canon && c == '\n')
                    break;  // one line per read
            }
            spin_unlock_irqrestore(&tty_lock, flags);
            tty_wake(t, 0, H_SIGNAL_WRITABLE);
            return k;
        }
        if(canon && t->eof) {
            t->eof = 0;
            spin_unlock_irqrestore(&tty_lock, flags);
            return 0;
        }
        uint64_t wait = 0;
        if(!canon && t->tio.c_cc[VMIN] == 0) {
            if(t->tio.c_cc[VTIME] == 0) {
                spin_unlock_irqrestore(&tty_lock, flags);
                return 0;
            }
            uint64_t now = clock_ns();
            if(deadline == 0)
                deadline = now + t->tio.c_cc[VTIME] * 100000000ULL;
            if(now >= deadline) {
                spin_unlock_irqrestore(&tty_lock, flags);
                return 0;
            }
            wait = deadline - now;
        }
        if(f && (f->mode & VFS_NONBLOCK)) {
            spin_unlock_irqrestore(&tty_lock, flags);
            return -EAGAIN;
        }
        waitq_reason("tty");
        int r = waitq_sleep_lock(&t->wq, wait, &tty_lock);
        if(r < 0 || (me && proc_interrupted(me))) {
            spin_unlock_irqrestore(&tty_lock, flags);
            return -EINTR;
        }
    }
}

int64_t tty_write(tty_t *t, vfile_t *f, const void *buf, uint64_t n) {
    process_t *me = get_cur_proc();
    uint64_t done = 0;
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    while(done < n) {
        if(t->hungup || !t->used) {
            spin_unlock_irqrestore(&tty_lock, flags);
            return done ? (int64_t) done : -EIO;
        }
        uint64_t before = done;
        while(done < n && q_room(&t->out) >= 2)
            out_char(t, ((const uint8_t *) buf)[done++]);
        if(done > before)
            kick(t);
        if(done == n)
            break;
        if(done > before) {
            // Wake the reader of the output before waiting for it
            spin_unlock_irqrestore(&tty_lock, flags);
            tty_wake(t, 0, H_SIGNAL_READABLE);
            flags = spin_lock_irqsave(&tty_lock);
            continue;
        }
        if(f && (f->mode & VFS_NONBLOCK)) {
            spin_unlock_irqrestore(&tty_lock, flags);
            if(done)
                tty_wake(t, 0, H_SIGNAL_READABLE);
            return done ? (int64_t) done : -EAGAIN;
        }
        waitq_reason("tty");
        if(waitq_sleep_lock(&t->wq, 0, &tty_lock) < 0 || (me && proc_interrupted(me))) {
            spin_unlock_irqrestore(&tty_lock, flags);
            if(done)
                tty_wake(t, 0, H_SIGNAL_READABLE);
            return done ? (int64_t) done : -EINTR;
        }
    }
    spin_unlock_irqrestore(&tty_lock, flags);
    tty_wake(t, 0, H_SIGNAL_READABLE);
    return done;
}

int tty_poll(tty_t *t) {
    process_t *me = get_cur_proc();
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    int ev = 0;
    if(t->hungup || !t->used) {
        ev = POLLIN | POLLHUP;
    } else {
        if(t->in.count > 0 || ((t->tio.c_lflag & ICANON) && t->eof) || background(t, me))
            ev |= POLLIN;
        if(q_room(&t->out) >= 2)
            ev |= POLLOUT;
    }
    spin_unlock_irqrestore(&tty_lock, flags);
    return ev;
}

static int user_buf(void *arg, uint64_t len, int write) {
    process_t *me = get_cur_proc();
    return me && vmm_user_ok(proc_pdir(me), (vmm_addr_t) arg, len, write);
}

int tty_ioctl(tty_t *t, int master, uint64_t req, void *arg) {
    process_t *me = get_cur_proc();
    int r = 0, sig = 0, sig_pgid = 0;
    if(req == TIOCCONS && !subject_privileged(H_SUBJECT_PRIV_CONSOLE))
        return -EPERM;
    switch(req) {
        case TCGETS:
        case TIOCGWINSZ:
        case TIOCGPGRP:
        case TIOCGSID:
        case FIONREAD:
        case TIOCOUTQ:
        case TIOCGPTN: {
            uint64_t len = req == TCGETS ? sizeof(struct termios) : req == TIOCGWINSZ ? sizeof(struct winsize) : sizeof(int);
            if(!user_buf(arg, len, 1))
                return -EFAULT;
            break;
        }
        case TCSETS:
        case TCSETSW:
        case TCSETSF:
            if(!user_buf(arg, sizeof(struct termios), 0))
                return -EFAULT;
            break;
        case TIOCSWINSZ:
            if(!user_buf(arg, sizeof(struct winsize), 0))
                return -EFAULT;
            break;
        case TIOCSPGRP:
            if(!user_buf(arg, sizeof(int), 0))
                return -EFAULT;
            break;
        case TCSBRK:
            // tcdrain: until the device took the output (a pty master read it)
            if(arg != NULL && !master) {
                uint64_t flags = spin_lock_irqsave(&tty_lock);
                while(t->out.count > 0 && t->used && !t->hungup) {
                    waitq_reason("tty");
                    if(waitq_sleep_lock(&t->wq, 0, &tty_lock) < 0 || (me && proc_interrupted(me))) {
                        spin_unlock_irqrestore(&tty_lock, flags);
                        return -EINTR;
                    }
                }
                spin_unlock_irqrestore(&tty_lock, flags);
            }
            return 0;
    }
    // The group must be checked without the tty lock (it takes the scheduler's)
    int new_pgid = (req == TIOCSPGRP) ? *(int *) arg : 0;
    int new_ok = (req == TIOCSPGRP && me) ? (new_pgid > 0 && group_in_session(new_pgid, me->sid)) : 0;

    uint64_t flags = spin_lock_irqsave(&tty_lock);
    int mine = me && ctty_of(me) == t;
    switch(req) {
        case TCGETS:
            memcpy(arg, &t->tio, sizeof(struct termios));
            break;
        case TCSETS:
        case TCSETSW:
        case TCSETSF: {
            int was_canon = t->tio.c_lflag & ICANON;
            uint8_t veof = t->tio.c_cc[VEOF];
            memcpy(&t->tio, arg, sizeof(struct termios));
            if(req == TCSETSF) {
                t->in.count = 0;
                t->line_len = 0;
                t->eof = 0;
            } else if(was_canon && !(t->tio.c_lflag & ICANON)) {
                commit_line(t);     // the line typed so far can be read now
                if(t->eof) {
                    // An end of input not read yet: the raw reader sees its key
                    q_put(&t->in, veof);
                    t->eof = 0;
                }
            }
            break;
        }
        case TIOCGWINSZ:
            memcpy(arg, &t->ws, sizeof(struct winsize));
            break;
        case TIOCSWINSZ:
            if(memcmp(&t->ws, arg, sizeof(struct winsize)) != 0) {
                memcpy(&t->ws, arg, sizeof(struct winsize));
                sig = SIGWINCH;
                sig_pgid = t->fg_pgid;
            }
            break;
        case TIOCGPGRP:
            if(!master && !mine)
                r = -ENOTTY;
            else
                *(int *) arg = t->fg_pgid;
            break;
        case TIOCSPGRP:
            if(!master && !mine)
                r = -ENOTTY;
            else if(!new_ok || (me && me->sid != t->sid))
                r = -EPERM;
            else
                t->fg_pgid = new_pgid;
            break;
        case TIOCGSID:
            if(t->sid == 0)
                r = -ENOTTY;
            else
                *(int *) arg = t->sid;
            break;
        case TIOCSCTTY:
            if(master || me == NULL)
                r = -EINVAL;
            else if(mine)
                r = 0;
            else if(me->sid != pid_of(me) || ctty_of(me) != NULL || (t->sid != 0 && t->sid != me->sid))
                r = -EPERM;
            else
                set_ctty(me, t);
            break;
        case TIOCNOTTY:
            if(master || !mine)
                r = -ENOTTY;
            else {
                me->ctty = 0;
                if(me->sid == pid_of(me)) {
                    t->sid = 0;
                    t->fg_pgid = 0;
                }
            }
            break;
        case FIONREAD:
            *(int *) arg = master ? (int) t->out.count : (int) t->in.count;
            break;
        case TIOCOUTQ:
            *(int *) arg = (int) t->out.count;
            break;
        case TCXONC:
            switch((uint64_t) arg) {
                case TCOOFF: t->stopped = 1; break;
                case TCOON: t->stopped = 0; kick(t); break;
                case TCIOFF: case TCION: break;    // no flow control characters to send
                default: r = -EINVAL;
            }
            break;
        case TCFLSH: {
            uint64_t q = (uint64_t) arg;
            if(q > TCIOFLUSH) {
                r = -EINVAL;
                break;
            }
            if(q == TCIFLUSH || q == TCIOFLUSH) {
                t->in.count = 0;
                t->line_len = 0;
                t->eof = 0;
            }
            if(q == TCOFLUSH || q == TCIOFLUSH)
                t->out.count = 0;
            break;
        }
        case TIOCCONS:
            if(master)
                r = -EINVAL;
            else if(console_redirect == t && console_redirect_gen == t->gen) {
                console_redirect = NULL;    // again: back to the console
            } else {
                console_redirect = t;
                console_redirect_gen = t->gen;
            }
            break;
        case TIOCGPTN:
            r = -ENOTTY;    // the pty driver answers it
            break;
        default:
            r = -ENOTTY;
    }
    spin_unlock_irqrestore(&tty_lock, flags);
    tty_changed(t);
    if(sig && sig_pgid > 0)
        proc_signal_pid(-sig_pgid, sig);
    return r;
}

/* ------------------------------------------------------------------------- */
/* The device side                                                           */
/* ------------------------------------------------------------------------- */

static uint64_t do_input(tty_t *t, const uint8_t *buf, uint64_t n, int drop) {
    int sig = 0, pgid = 0;
    uint64_t i = 0;
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    for(; i < n && (drop || input_fits(t, buf[i])); i++) {
        int s = input_char(t, buf[i]);
        if(s) {
            sig = s;
            pgid = t->fg_pgid;
        }
    }
    kick(t);    // the echo
    spin_unlock_irqrestore(&tty_lock, flags);
    tty_wake(t, SIG_ANY, H_SIGNAL_READABLE);      // the echo
    if(sig && pgid > 0)
        proc_signal_pid(-pgid, sig);
    return i;
}

void tty_input(tty_t *t, const uint8_t *buf, uint64_t n) {
    do_input(t, buf, n, 1);
}

uint64_t tty_input_fit(tty_t *t, const uint8_t *buf, uint64_t n) {
    return do_input(t, buf, n, 0);
}

int64_t tty_out_read(tty_t *t, vfile_t *f, void *buf, uint64_t n) {
    process_t *me = get_cur_proc();
    if(n == 0)
        return 0;
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    while(t->out.count == 0 || t->stopped) {
        if(t->opened && t->opens == 0) {
            spin_unlock_irqrestore(&tty_lock, flags);
            return -EIO;
        }
        if(f && (f->mode & VFS_NONBLOCK)) {
            spin_unlock_irqrestore(&tty_lock, flags);
            return -EAGAIN;
        }
        waitq_reason("tty");
        if(waitq_sleep_lock(&t->wq, 0, &tty_lock) < 0 || (me && proc_interrupted(me))) {
            spin_unlock_irqrestore(&tty_lock, flags);
            return -EINTR;
        }
    }
    uint64_t k = 0;
    while(k < n && t->out.count)
        ((uint8_t *) buf)[k++] = q_get(&t->out);
    spin_unlock_irqrestore(&tty_lock, flags);
    tty_wake(t, H_SIGNAL_WRITABLE, 0);
    return k;
}

int tty_out_poll(tty_t *t) {
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    int ev = q_room(&t->in) > t->line_len ? POLLOUT : 0;
    if(t->out.count && !t->stopped)
        ev |= POLLIN;
    if(t->opened && t->opens == 0)
        ev |= POLLHUP;
    spin_unlock_irqrestore(&tty_lock, flags);
    return ev;
}

void tty_hangup(tty_t *t) {
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    t->hungup = 1;
    int hup = t->fg_pgid;
    spin_unlock_irqrestore(&tty_lock, flags);
    tty_changed(t);
    // The programs of the terminal learn the device is gone
    if(hup > 0)
        proc_signal_pid(-hup, SIGHUP);
}

/* ------------------------------------------------------------------------- */
/* /dev/console and /dev/tty                                                 */
/* ------------------------------------------------------------------------- */

tty_t *tty_console() {
    return tty_get(TTY_SERIAL);
}

// The terminal a /dev/console or /dev/tty file stands for (set at open)
static tty_t *file_tty(vfile_t *f) {
    return (tty_t *) f->priv;
}

static int console_open(vfile_t *f) {
    tty_t *t = tty_console();
    if(t == NULL)
        return -ENXIO;
    int r = tty_open(t, f);
    if(r == 0)
        f->priv = t;
    return r;
}

static int tty_dev_open(vfile_t *f) {
    process_t *me = get_cur_proc();
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    tty_t *t = ctty_of(me);
    spin_unlock_irqrestore(&tty_lock, flags);
    if(t == NULL)
        return -ENXIO;
    int r = tty_open(t, f);
    if(r == 0)
        f->priv = t;
    return r;
}

static void dev_close(vfile_t *f) {
    if(f->priv)
        tty_close(file_tty(f));
    f->priv = NULL;
}

static int64_t dev_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    return tty_read(file_tty(f), f, buf, n);
}

static int64_t dev_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    return tty_write(file_tty(f), f, buf, n);
}

// /dev/console writes go to the terminal of TIOCCONS while it lives
static int64_t console_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    uint64_t flags = spin_lock_irqsave(&tty_lock);
    tty_t *t = console_redirect;
    if(t && (!t->used || t->gen != console_redirect_gen || t->hungup))
        t = console_redirect = NULL;
    spin_unlock_irqrestore(&tty_lock, flags);
    return tty_write(t ? t : file_tty(f), t ? NULL : f, buf, n);
}

static int dev_poll(vfile_t *f) {
    return tty_poll(file_tty(f));
}

static sigsrc_t *dev_source(vfile_t *f) {
    return &file_tty(f)->src;
}

static int dev_ioctl(vfile_t *f, uint64_t req, void *arg) {
    return tty_ioctl(file_tty(f), 0, req, arg);
}

static const file_ops_t console_ops = {
    .open = console_open, .read = dev_read, .write = console_write, .close = dev_close,
    .ioctl = dev_ioctl, .poll = dev_poll, .source = dev_source, .stream = 1,
};

static const file_ops_t tty_dev_ops = {
    .open = tty_dev_open, .read = dev_read, .write = dev_write, .close = dev_close,
    .ioctl = dev_ioctl, .poll = dev_poll, .source = dev_source, .stream = 1,
};

int tty_is_file(vfile_t *f) {
    return serial_is_tty_file(f) ||
           (f && f->vn && f->vn->fops && (f->vn->fops == &console_ops || f->vn->fops == &tty_dev_ops ||
                                         f->vn->fops->ioctl == dev_ioctl));
}

tty_t *tty_of_file(vfile_t *f) {
    return (tty_is_file(f) || pty_slave_is(f)) ? (tty_t *) f->priv : NULL;
}

void tty_register() {
    devfs_register("console", &console_ops, 0, NULL);
    devfs_register("tty", &tty_dev_ops, 0, NULL);
}
