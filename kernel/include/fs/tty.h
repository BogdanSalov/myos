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

#ifndef TTY_H
#define TTY_H

#include <types.h>
#include <fs/vfs.h>
#include <proc/proc.h>
#include <shared/termios.h>

/*
 * The terminal core (kernel/fs/tty.c): one line discipline, termios, sessions and the
 * foreground group for every terminal. A driver says where the output goes and
 * feeds what was typed with tty_input:
 *   - pty (kernel/fs/pty.c): the master reads the output, its writes are the input
 *   - ttyS0 (kernel/drivers/x86/serial.c): COM1, also the kernel's console
 * /dev/console is ttyS0, its writes go to the terminal named with TIOCCONS.
 * /dev/tty is the controlling terminal of the process that opens it.
 */

#define TTY_BUF         4096
#define TTY_LINE        1024
#define TTY_MAX         20
#define TTY_PTY_FIRST   0       // pty N is terminal N
#define TTY_PTY_LAST    15
#define TTY_SERIAL      16      // ttyS0

typedef struct {
    uint8_t b[TTY_BUF];
    uint32_t head, count;
} tty_queue_t;

typedef struct tty tty_t;

typedef struct tty_driver {
    // New output is in t->out (tty lock held): a driver that sends it itself
    // (serial) empties the queue here. NULL: someone reads it (pty master)
    void (*output)(tty_t *t);
    // The last open file of the terminal side closed (no lock held)
    void (*closed)(tty_t *t);
} tty_driver_t;

struct tty {
    int index;
    uint32_t gen;               // changes when the slot is reused
    int used;
    const tty_driver_t *drv;
    void *priv;
    int opens;                  // open files of the terminal side
    int opened;                 // it was opened once (a pty master sees EIO when none is left)
    int hungup;                 // the device side is gone: reads give 0, writes EIO
    int stopped;                // output stopped (TCXONC TCOOFF)
    tty_queue_t in;             // typed, ready for the programs (whole lines with ICANON)
    tty_queue_t out;            // written by the programs and the echo
    char line[TTY_LINE];        // ICANON: the line being edited
    int line_len;
    int eof;                    // VEOF on an empty line: the next read gives 0
    struct termios tio;
    struct winsize ws;
    int sid;                    // session it is the controlling terminal of (0: none)
    int fg_pgid;                // foreground process group
    // From here on kept when the slot is reused
    waitq_t wq;                 // readers and writers of both sides
    sigsrc_t src;               // who watches the terminal side
    sigsrc_t dev_src;           // who watches the device side (pty master)
};

// A free terminal in [first, last] (its slot is reused, never freed), NULL if none
tty_t *tty_create(int first, int last, const tty_driver_t *drv, void *priv);
void tty_release(tty_t *t);         // both sides gone: the slot can be reused
tty_t *tty_get(int index);          // NULL if not in use
void tty_lock_all(uint64_t *flags);
void tty_unlock_all(uint64_t flags);

// The terminal side: what programs open
int tty_open(tty_t *t, vfile_t *f);
void tty_close(tty_t *t);
int64_t tty_read(tty_t *t, vfile_t *f, void *buf, uint64_t n);
int64_t tty_write(tty_t *t, vfile_t *f, const void *buf, uint64_t n);
int tty_poll(tty_t *t);
int tty_ioctl(tty_t *t, int master, uint64_t req, void *arg);

// The device side
void tty_input(tty_t *t, const uint8_t *buf, uint64_t n);          // drops what doesn't fit
uint64_t tty_input_fit(tty_t *t, const uint8_t *buf, uint64_t n);   // stops there: how much it took
int64_t tty_out_read(tty_t *t, vfile_t *f, void *buf, uint64_t n);
int tty_out_poll(tty_t *t);
int tty_out_get(tty_t *t, uint8_t *c);  // one output byte (tty lock held), 0 if none
void tty_hangup(tty_t *t);              // SIGHUP to the foreground group, reads give 0

// Sessions
int tty_set_fg(process_t *me, int pgid, int only_if_fg);   // 1 if me has a terminal
int tty_ctty_index(process_t *p);       // -1 if none
int tty_is_ctty(process_t *p, tty_t *t);    // t is its controlling terminal (tty lock held)
int tty_is_fg(process_t *p);            // its group is the foreground of its terminal
int tty_ctty_peek(process_t *p);        // tty_ctty_index without the lock (under sched_lock)
void tty_make_ctty(process_t *p, tty_t *t);  // p leads a session: t becomes its terminal
void tty_session_end(process_t *p);     // p ended: if it led a session, hang up its terminal

// /dev/console, /dev/tty; ttyS0 is registered by the serial driver
void tty_register();
tty_t *tty_console();                   // the kernel's console terminal (ttyS0)
int tty_is_file(vfile_t *f);            // f is a terminal (either side)
tty_t *tty_of_file(vfile_t *f);         // the terminal of a slave-side open (not a pty master), else NULL

#endif
