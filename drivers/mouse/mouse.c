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

#include <hal/timer.h>
#include <hal/gdt.h>
#include <hal/idt.h>
#include <drivers/mouse.h>
#include <drivers/video.h>
#include <drivers/io.h>
#include <hal/hal.h>
#include <drivers/keyboard.h>
#include <drivers/input.h>
#include <kmsg.h>
#include <lib/input.h>

uint8_t mouse_cycle = 0;
char mouse_byte[4];
static int packet_size = 3;     // 4 with a wheel (IntelliMouse)

static void mouse_irq(struct regs *r) {
    (void) r;
    mouse_handler();
}

/**
 * type is the status bit: 1 waits for a byte to read (output buffer full),
 * 2 for room to write (input buffer empty). Bounded like ps2_wait_write
 */
void mouse_wait(uint8_t type) {
    uint32_t start = get_total_ticks(), spins = 0;
    uint32_t deadline = start + PS2_TIMEOUT_MS;
    uint32_t expect = (type == 1) ? 1 : 0;

    while((int32_t)(get_total_ticks() - deadline) < 0) {
        if((inportb(MOUSE_STATUS) & type) == expect)
            return;
        if(get_total_ticks() == start && ++spins == PS2_MAX_SPINS)
            return;
    }
}

void mouse_write(uint8_t write) {
    // Room to write (2), not a byte to read (1): with 1 every write waited the
    // whole timeout and then wrote without checking the controller was ready
    mouse_wait(2);
    outportb(MOUSE_STATUS, MOUSE_WRITE);
    mouse_wait(2);
    outportb(MOUSE_PORT, write);
}

uint8_t mouse_read() {
    mouse_wait(1);
    return inportb(MOUSE_PORT);
}

static mouse_info_t info;

mouse_info_t *get_mouse_info() {
    return &info;
}

int mouse_has_wheel() {
    return packet_size == 4;
}

/**
 * A whole packet: moves the kernel's pointer and reports the events to
 * /dev/input/mouse (motion, wheel, buttons that changed, then SYN_REPORT)
 */
static void mouse_packet() {
    uint8_t b0 = (uint8_t) mouse_byte[0];
    if(b0 & 0xC0)
        return;     // overflow: the motion is not valid
    // 9 bit motion: the sign bits are in the first byte; PS/2 y grows upwards
    int dx = (int) (uint8_t) mouse_byte[1] - ((b0 & 0x10) ? 256 : 0);
    int dy = (int) (uint8_t) mouse_byte[2] - ((b0 & 0x20) ? 256 : 0);
    int dz = (packet_size == 4) ? (int) (int8_t) (mouse_byte[3] << 4) >> 4 : 0;     // 4 bit signed
    uint32_t buttons = b0 & (LEFT_CLICK | RIGHT_CLICK | MIDDLE_CLICK);
    
    info.x += dx;
    info.y -= dy;
    mouse_check_bounds();
    uint32_t changed = buttons ^ info.button;
    info.button = buttons;
    if(dx)
        input_report(INPUT_DEV_MOUSE, EV_REL, REL_X, dx, 0);
    if(dy)
        input_report(INPUT_DEV_MOUSE, EV_REL, REL_Y, -dy, 0);
    if(dz)
        input_report(INPUT_DEV_MOUSE, EV_REL, REL_WHEEL, -dz, 0);    // PS/2: > 0 is towards the user
    static const uint16_t codes[3] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE };
    for(int i = 0; i < 3; i++)
        if(changed & (1u << i))
            input_report(INPUT_DEV_MOUSE, EV_KEY, codes[i], (buttons >> i) & 1, 0);
    if(dx || dy || dz || changed)
        input_sync(INPUT_DEV_MOUSE);
}

void mouse_handler() {
    uint8_t status = inportb(MOUSE_STATUS);
    while(status & MOUSE_BBIT) {
        char mouse_in = inportb(MOUSE_PORT);
        if(!(status & MOUSE_F_BIT)) {
            // A keyboard byte: it used to be thrown away, losing the key
            keyboard_handle_scancode((uint8_t) mouse_in);
        } else if(mouse_cycle == 0 && !(mouse_in & MOUSE_V_BIT)) {
            // Not the first byte of a packet (bit 3 is always set there): resync
        } else {
            mouse_byte[mouse_cycle++] = mouse_in;
            if(mouse_cycle == packet_size) {
                mouse_cycle = 0;
                mouse_packet();
            }
        }
        status = inportb(MOUSE_STATUS);
    }
}

void mouse_check_bounds() {
    int w = video_width(), h = video_height();
    if(info.x >= w)
        info.x = w - 1;
    else if(info.x < 0)
        info.x = 0;
    if(info.y >= h)
        info.y = h - 1;
    else if(info.y < 0)
        info.y = 0;
}

/**
 * A byte for the mouse, then its ACK (0xFA) is read
 */
static void mouse_cmd(uint8_t b) {
    mouse_write(b);
    if(ps2_wait_read())
        inportb(MOUSE_PORT);
}

void mouse_init() {
    info.x = 0;
    info.y = 0;
    disable_int();
    
    // Read the configuration only after emptying the buffer: a pending key byte
    // used to be taken as the configuration and could disable the keyboard
    ps2_command(0xA8);                  // enable the mouse port
    uint8_t config = ps2_read_config();
    config |= 0x02;                     // mouse interrupt (IRQ12)
    config &= ~0x20;                    // mouse clock enabled
    config |= 0x01;                     // keep the keyboard interrupt on
    config &= ~0x10;                    // keep the keyboard clock on
    ps2_write_config(config);
    
    mouse_cmd(0xF6);                    // default settings
    // IntelliMouse: the sample rates 200, 100, 80 in a row turn the wheel on, then
    // the device id is 3 and packets have a 4th byte
    static const uint8_t rates[3] = { 200, 100, 80 };
    for(int i = 0; i < 3; i++) {
        mouse_cmd(0xF3);
        mouse_cmd(rates[i]);
    }
    mouse_cmd(0xF2);                    // get the device id (after the ACK)
    packet_size = (ps2_wait_read() && inportb(MOUSE_PORT) == 3) ? 4 : 3;
    mouse_cmd(0xF3);                    // back to 100 samples a second
    mouse_cmd(100);
    mouse_cmd(0xF4);                    // enable data reporting
    ps2_flush();
    
    install_ir(44, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &mouse_irq);
    irq_set_name(44, "mouse");
    enable_int();
    printk(KERN_INFO "Mouse: PS/2%s\n", packet_size == 4 ? " with a wheel" : "");
}
