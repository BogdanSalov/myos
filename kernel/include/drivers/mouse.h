#ifndef MOUSE_H
#define MOUSE_H

#include <types.h>

/*
 * The kernel's pointer and the reports of every pointing device, and the PS/2
 * mouse (kernel/drivers/mouse/mouse.c), driven by the controller (drivers/i8042.h)
 */
int mouse_setup();                  // at boot: starts the PS/2 mouse, -1 if there is none
void mouse_receive(uint8_t byte);   // a byte of its packets, one caller at a time

typedef struct pointer_state {
    int x, y;                       // on the screen
    uint32_t buttons;               // held on any device, bits as in mouse_report
} pointer_state_t;

pointer_state_t mouse_pointer();
int mouse_has_wheel();              // any mouse with a wheel
void mouse_wheel_count(int delta);  // one was plugged in (1) or out (-1)

// Buttons of mouse_report: bit 0 left, 1 right, 2 middle, 3 side, 4 extra
#define MOUSE_BUTTONS   5
// A pointing device's report (PS/2, USB HID): motion (y grows downwards), wheel
// (> 0: away from the user), horizontal wheel (> 0: right), the buttons held
// now. *held: this device's buttons of its last report (starts at 0)
void mouse_report(uint32_t *held, int dx, int dy, int wheel, int hwheel, uint32_t buttons);
// The same with an absolute position: x in 0..xmax, y in 0..ymax = the screen
void mouse_report_abs(uint32_t *held, uint32_t x, uint32_t xmax, uint32_t y, uint32_t ymax, int wheel, int hwheel,
                      uint32_t buttons);

#endif
