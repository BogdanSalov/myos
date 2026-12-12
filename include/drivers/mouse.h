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

#ifndef MOUSE_H
#define MOUSE_H

#include <types.h>

#define MOUSE_PORT   0x60
#define MOUSE_STATUS 0x64
#define MOUSE_ABIT   0x02
#define MOUSE_BBIT   0x01
#define MOUSE_WRITE  0xD4
#define MOUSE_F_BIT  0x20
#define MOUSE_V_BIT  0x08

#define LEFT_CLICK      0x1
#define RIGHT_CLICK     0x2
#define MIDDLE_CLICK    0x4

typedef struct mouse_info {
    int x;
    int y;
    uint32_t button;        // held buttons: LEFT_CLICK | RIGHT_CLICK | MIDDLE_CLICK
} mouse_info_t;

void mouse_wait(uint8_t type);
void mouse_write(uint8_t write);
uint8_t mouse_read();
mouse_info_t *get_mouse_info();
void mouse_handler();
void mouse_check_bounds();
void mouse_init();
int mouse_has_wheel();      // IntelliMouse found (4 byte packets) or a USB mouse with a wheel

// Buttons of mouse_report: bit 0 left, 1 right, 2 middle, 3 side, 4 extra
#define MOUSE_BUTTONS   5
// A pointing device's report (PS/2, USB HID): motion (y grows downwards), wheel
// (> 0: away from the user), horizontal wheel (> 0: right), the buttons held
// now. *held: this device's buttons of its last report (starts at 0)
void mouse_report(uint32_t *held, int dx, int dy, int wheel, int hwheel, uint32_t buttons);
// The same with an absolute position: x in 0..xmax, y in 0..ymax = the screen
void mouse_report_abs(uint32_t *held, uint32_t x, uint32_t xmax, uint32_t y, uint32_t ymax, int wheel, int hwheel,
                      uint32_t buttons);
// A mouse with a wheel was plugged in (1) or out (-1)
void mouse_wheel_count(int delta);

#endif
