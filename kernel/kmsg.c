/*
 * Kernel log ring buffer (kernel/include/kmsg.h)
 */

#include <proc/spinlock.h>
#include <kmsg.h>
#include <drivers/video.h>
#include <drivers/serial.h>
#include <arch/x86_64/clock.h>
#include <proc/mutex.h>
#include <boot_info.h>
#include <shared/string.h>
#include <stdarg.h>

int console_loglevel = CONSOLE_LOGLEVEL;

// The log: the oldest lines are dropped when it is full (always whole lines)
static char log_buf[KMSG_SIZE];
static uint64_t log_start = 0;  // first byte (index into the ring)
static uint64_t log_len = 0;

static void log_append(const char *s, uint64_t n) {
    if(n >= KMSG_SIZE)
        return;
    // Make room: drop the first lines
    while(log_len + n > KMSG_SIZE) {
        while(log_len > 0) {
            char c = log_buf[log_start];
            log_start = (log_start + 1) % KMSG_SIZE;
            log_len--;
            if(c == '\n')
                break;
        }
    }
    for(uint64_t i = 0; i < n; i++)
        log_buf[(log_start + log_len + i) % KMSG_SIZE] = s[i];
    log_len += n;
}

void kmsg_init() {
    char v[8];
    if(cmdline_get("debug", v, sizeof(v)))
        console_loglevel = 7;
    if(cmdline_get("quiet", v, sizeof(v)))
        console_loglevel = 3;
    if(cmdline_get("loglevel", v, sizeof(v)) && v[0] >= '0' && v[0] <= '7')
        console_loglevel = v[0] - '0';
}

static spinlock_t kmsg_lock = SPINLOCK_INIT("kmsg");

// Start of a line in the log (the level and the time are added)
static int at_line_start = 1;

void printk(char *fmt, ...) {
    char str[512];
    int level = LOGLEVEL_DEFAULT;
    if(fmt[0] == '<' && fmt[1] >= '0' && fmt[1] <= '7' && fmt[2] == '>') {
        level = fmt[1] - '0';
        fmt += 3;
    }
    va_list args;
    va_start(args, fmt);
    vsnprintf(str, sizeof(str), fmt, args);
    va_end(args);

    uint32_t ms = get_total_ticks();
    uint64_t flags = spin_lock_irqsave(&kmsg_lock);
    // The log: one header per line
    for(char *p = str; *p; ) {
        if(at_line_start) {
            char head[32];
            int n = snprintf(head, sizeof(head), "<%d>[%5u.%03u] ", level, ms / 1000, ms % 1000);
            log_append(head, n);
            at_line_start = 0;
        }
        char *e = p;
        while(*e && *e != '\n')
            e++;
        if(*e == '\n') {
            e++;
            at_line_start = 1;
        }
        log_append(p, e - p);
        p = e;
    }
    spin_unlock_irqrestore(&kmsg_lock, flags);
    // COM1 gets everything, the early console only the important messages
    serial_write(str);
    if(level <= console_loglevel)
        earlycon_write(str, strlen(str));
}

uint64_t kmsg_read(char *buf, uint64_t off, uint64_t n) {
    uint64_t flags = spin_lock_irqsave(&kmsg_lock);
    uint64_t got = 0;
    if(off < log_len) {
        got = log_len - off;
        if(got > n)
            got = n;
        for(uint64_t i = 0; i < got; i++)
            buf[i] = log_buf[(log_start + off + i) % KMSG_SIZE];
    }
    spin_unlock_irqrestore(&kmsg_lock, flags);
    return got;
}

uint64_t kmsg_size() {
    return log_len;
}
