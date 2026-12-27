#ifndef I8042_H
#define I8042_H

#include <types.h>

/*
 * The PS/2 controller (kernel/drivers/input/i8042.c). Laptops still have their
 * keyboard, and some their touchpad, behind it.
 *
 * The keyboard and the mouse share one data port, so the controller owns the
 * ports and both interrupts: it reads every byte once, in order, and gives it to the
 * driver of the port it came from
 */
typedef enum { I8042_KEYBOARD, I8042_MOUSE } i8042_port_t;

// At boot: the controller, then the devices on its ports (keyboard_setup, mouse_setup)
void i8042_init();

/*
 * For the setup functions only (interrupts off).
 * i8042_send: a byte to the device, 0 when it acknowledges it, -1 if not.
 * i8042_reply: the next byte the device sends, -1 if none comes
 */
int i8042_send(i8042_port_t port, uint8_t byte);
int i8042_reply(i8042_port_t port);

#endif
