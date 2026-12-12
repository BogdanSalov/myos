#ifndef DRIVERS_INPUT_H
#define DRIVERS_INPUT_H

#include <types.h>

/*
 * Input events for programs (drivers/input/input.c): /dev/input/keyboard and
 * /dev/input/mouse. The drivers report events from their interrupt handlers;
 * every open of the device has its own queue. Event layout: include/lib/input.h
 */

#define INPUT_DEV_KEYBOARD  0
#define INPUT_DEV_MOUSE     1
#define INPUT_DEVS          2

void input_register_devices();      // called by devfs_init
// One event (interrupt context is fine); input_sync ends a group (SYN_REPORT)
void input_report(int dev, uint16_t type, uint16_t code, int32_t value, uint32_t ch);
void input_sync(int dev);
// An open has grabbed the device: keys don't go to the terminal
int input_grabbed(int dev);

#endif
