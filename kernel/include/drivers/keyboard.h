#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <types.h>

/*
 * The PS/2 keyboard (kernel/drivers/keyboard/keyboard.c), driven by the PS/2
 * controller (drivers/i8042.h)
 */
void keyboard_setup();                  // at boot: starts the device
void keyboard_receive(uint8_t byte);    // a scan code byte, one caller at a time
uint32_t keyboard_mods();               // INPUT_MOD_* held (kernel/include/shared/input.h)

#endif
