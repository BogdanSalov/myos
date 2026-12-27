#ifndef KMSG_H
#define KMSG_H

#include <types.h>

/*
 * Kernel log: every printk message goes to a ring buffer (read with MX_INFO_LOG,
 * the dmesg program) and to the serial port COM1. Only the important ones
 * (level <= console_loglevel) are also printed on the screen.
 *
 * The level is a prefix of the message:   printk(KERN_ERR "disk: read failed\n");
 * Without a prefix the level is KERN_INFO.
 * Kernel command line: loglevel=N (0-7) changes what reaches the screen, "debug" = 7
 */
#define KERN_EMERG      "<0>"
#define KERN_ALERT      "<1>"
#define KERN_CRIT       "<2>"
#define KERN_ERR        "<3>"
#define KERN_WARNING    "<4>"
#define KERN_NOTICE     "<5>"
#define KERN_INFO       "<6>"
#define KERN_DEBUG      "<7>"

#define LOGLEVEL_DEFAULT    6       // a message without a prefix
#define CONSOLE_LOGLEVEL    4       // errors and warnings on the screen

#define KMSG_SIZE       (32 * 1024)

extern int console_loglevel;

void printk(char *fmt, ...);
void kmsg_init();           // reads loglevel= from the command line
// Copies the log from byte off; returns the bytes copied. Lines look like "<6>[   1.234] text\n"
uint64_t kmsg_read(char *buf, uint64_t off, uint64_t n);
uint64_t kmsg_size();       // bytes in the log now

#endif
