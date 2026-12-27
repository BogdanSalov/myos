/*
 * Serial port COM1 (kernel/drivers/x86/serial.c)
 */

#ifndef SERIAL_H
#define SERIAL_H

void serial_init();
void serial_write(char *str);    // the kernel log
struct vfile;
int serial_is_tty_file(const struct vfile *f);
void serial_register();          // /dev/ttyS0 (devfs_init)
void serial_start();             // its receiving thread (pid 1)

#endif
