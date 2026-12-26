/*
 *  Copyright 2016 Davide Pianca
 *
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
 * Serial port COM1: a copy of the kernel log (printk), and the terminal
 * /dev/ttyS0 (kernel/fs/tty.c), which is also /dev/console: with qemu -serial stdio a
 * shell can run there without any screen or keyboard.
 *
 * Received bytes: the interrupt (IRQ 4) puts them in a ring, the kernel thread
 * "serial" gives them to the line discipline (signals can't be sent from an
 * interrupt). The output is sent at once (polled, like printk).
 */

#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <proc/atomic.h>
#include <proc/proc.h>
#include <proc/mutex.h>
#include <drivers/serial.h>
#include <drivers/video.h>
#include <drivers/io.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/timer.h>
#include <fs/tty.h>
#include <fs/devfs.h>
#include <shared/errno.h>

#define COM1 0x3F8
#define RX_SIZE 256

static int serial_ok = 0;
static spinlock_t serial_lock = SPINLOCK_INIT("serial");

void serial_init() {
    outportb(COM1 + 1, 0x00);   // no interrupts
    outportb(COM1 + 3, 0x80);   // divisor follows
    outportb(COM1 + 0, 0x01);   // 115200 baud
    outportb(COM1 + 1, 0x00);
    outportb(COM1 + 3, 0x03);   // 8 bits, no parity, 1 stop bit
    outportb(COM1 + 2, 0xC7);   // FIFO on
    outportb(COM1 + 4, 0x0B);
    // Loopback test: no port (or a broken one) gives back something else
    outportb(COM1 + 4, 0x1E);
    outportb(COM1 + 0, 0xAE);
    serial_ok = (inportb(COM1 + 0) == 0xAE);
    outportb(COM1 + 4, 0x0F);
}

static void serial_putc(char c) {
    // Wait until the transmitter is ready (with a timeout: the port may be unplugged)
    for(int i = 0; i < 100000 && !(inportb(COM1 + 5) & 0x20); i++);
    outportb(COM1, c);
}

// The kernel log: NL becomes CR NL here (the terminal does it with ONLCR)
void serial_write(char *str) {
    if(!serial_ok)
        return;
    uint64_t flags = spin_lock_irqsave(&serial_lock);
    for(; *str; str++) {
        if(*str == '\n')
            serial_putc('\r');
        serial_putc(*str);
    }
    spin_unlock_irqrestore(&serial_lock, flags);
}

/* ------------------------------------------------------------------------- */
/* /dev/ttyS0                                                                */
/* ------------------------------------------------------------------------- */

static tty_t *ttys0;
/*
 * Receive ring: one writer (the interrupt handler: rx[] then rx_head) and one
 * reader (the "serial" thread: rx[] then rx_tail), maybe on different CPUs.
 * Without a lock: the index is published with a release store after the data,
 * and read with an acquire load before the data (proc/atomic.h)
 */
static uint8_t rx[RX_SIZE];
static uint32_t rx_head, rx_tail;
static waitq_t rx_wq = WAITQ_INIT;

// Output of the terminal (tty lock held): COM1, and the screen while no
// program has it (the early console)
static void ttys0_output(tty_t *t) {
    char buf[129];
    int n = 0;
    uint8_t c;
    uint64_t flags = spin_lock_irqsave(&serial_lock);
    while(tty_out_get(t, &c)) {
        if(serial_ok)
            serial_putc(c);
        buf[n++] = c;
        if(n == 128) {
            earlycon_write(buf, n);
            n = 0;
        }
    }
    spin_unlock_irqrestore(&serial_lock, flags);
    if(n)
        earlycon_write(buf, n);
}

static const tty_driver_t ttys0_driver = { .output = ttys0_output };

static void serial_irq(struct regs *r) {
    (void) r;
    while(inportb(COM1 + 5) & 0x01) {
        uint8_t c = inportb(COM1);
        uint32_t head = rx_head;    // only this handler writes it
        uint32_t next = (head + 1) % RX_SIZE;
        if(next != load_acquire32(&rx_tail)) {     // full: the byte is lost
            rx[head] = c;
            store_release32(&rx_head, next);
        }
    }
    waitq_wake(&rx_wq);
}

// Kernel thread: what came in goes through the line discipline
static void serial_rx_main() {
    while(1) {
        uint8_t buf[64];
        int n = 0;
        uint64_t f = irq_save();
        uint32_t tail = rx_tail;    // only this thread writes it
        while(1) {
            // The wake count first: a byte stored after the check wakes us anyway
            uint32_t seq = waitq_seq(&rx_wq);
            if(tail != load_acquire32(&rx_head))
                break;
            waitq_reason("serial");
            waitq_sleep_seq(&rx_wq, seq, 0);
        }
        uint32_t head = load_acquire32(&rx_head);
        while(n < (int) sizeof(buf) && tail != head) {
            buf[n++] = rx[tail];
            tail = (tail + 1) % RX_SIZE;
        }
        store_release32(&rx_tail, tail);
        irq_restore(f);
        tty_input(ttys0, buf, n);
    }
}

static int ttys0_open(vfile_t *f) {
    int r = tty_open(ttys0, f);
    if(r == 0)
        f->priv = ttys0;
    return r;
}

static void ttys0_close(vfile_t *f) {
    if(f->priv)
        tty_close(ttys0);
    f->priv = NULL;
}

static int64_t ttys0_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) off;
    return tty_read(ttys0, f, buf, n);
}

static int64_t ttys0_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) off;
    return tty_write(ttys0, f, buf, n);
}

static int ttys0_poll(vfile_t *f) {
    (void) f;
    return tty_poll(ttys0);
}

static sigsrc_t *ttys0_source(vfile_t *f) {
    (void) f;
    return &ttys0->src;
}

static int ttys0_ioctl(vfile_t *f, uint64_t req, void *arg) {
    (void) f;
    return tty_ioctl(ttys0, 0, req, arg);
}

static const file_ops_t ttys0_ops = {
    .open = ttys0_open, .read = ttys0_read, .write = ttys0_write, .close = ttys0_close,
    .ioctl = ttys0_ioctl, .poll = ttys0_poll, .source = ttys0_source, .stream = 1,
};

/**
 * /dev/ttyS0 (devfs_init). It exists without a port too: then its output only
 * reaches the early console
 */
int serial_is_tty_file(const struct vfile *f) {
    return f && f->vn && f->vn->fops == &ttys0_ops;
}

void serial_register() {
    ttys0 = tty_create(TTY_SERIAL, TTY_SERIAL, &ttys0_driver, NULL);
    if(ttys0 == NULL)
        return;
    devfs_register("ttyS0", &ttys0_ops, 0, NULL);
    if(serial_ok) {
        install_ir(36, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &serial_irq);
        irq_set_name(36, "serial");
        outportb(COM1 + 1, 0x01);   // interrupt when a byte arrives
    }
}

/**
 * Starts the receiving thread (needs the scheduler)
 */
void serial_start() {
    if(ttys0 && serial_ok)
        start_kernel_proc("serial", &serial_rx_main);
}
