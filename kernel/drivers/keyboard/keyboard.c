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

#include <proc/spinlock.h>
#include <arch/x86_64/timer.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/hal.h>
#include <drivers/keyboard.h>
#include <drivers/io.h>
#include <drivers/input.h>
#include <shared/input.h>

enum KBD_PORTS {
	KBD_CHECK = 0x64,
	KBD_IN = 0x60,
};

static void keyboard_irq(struct regs *r) {
    (void) r;
    keyboard_read_key();
}

/*
 * PS/2 controller (8042) helpers, shared with the mouse driver
 */
/*
 * The waits end after PS2_TIMEOUT_MS. If the ms count doesn't move they stop after
 * PS2_MAX_SPINS reads of the status (the old bound): with clocksource=pit it only
 * moves on timer interrupts, which are off in keyboard_init/mouse_init, and a
 * missing controller (status 0xFF, bit 1 always set) would hang the boot
 */
void ps2_wait_write() {
    // Input buffer full (bit 1): the controller is not ready for a new byte
    uint32_t start = get_total_ticks(), spins = 0;
    uint32_t deadline = start + PS2_TIMEOUT_MS;

    while((int32_t)(get_total_ticks() - deadline) < 0) {
        if((inportb(KBD_CHECK) & 0x02) == 0)
            return;
        if(get_total_ticks() == start && ++spins == PS2_MAX_SPINS)
            return;
    }
}

int ps2_wait_read() {
    // Output buffer full (bit 0): a byte is ready on port 0x60
    uint32_t start = get_total_ticks(), spins = 0;
    uint32_t deadline = start + PS2_TIMEOUT_MS;

    while((int32_t)(get_total_ticks() - deadline) < 0) {
        if((inportb(KBD_CHECK) & 0x01))
            return 1;
        if(get_total_ticks() == start && ++spins == PS2_MAX_SPINS)
            break;
    }

    return 0;
}

void ps2_flush() {
    // Throw away bytes left by the BIOS or the bootloader (e.g. the release of the
    // Enter key pressed in the GRUB menu)
    for(int i = 0; i < 64 && (inportb(KBD_CHECK) & 0x01); i++)
        inportb(KBD_IN);
}

void ps2_command(uint8_t cmd) {
    ps2_wait_write();
    outportb(KBD_CHECK, cmd);
}

uint8_t ps2_read_config() {
    ps2_flush();
    ps2_command(0x20);
    if(!ps2_wait_read())
        return 0x47; // sane default: both IRQs, translation, system flag
    return inportb(KBD_IN);
}

void ps2_write_config(uint8_t config) {
    ps2_command(0x60);
    ps2_wait_write();
    outportb(KBD_IN, config);
}

/**
 * Sends a byte to the keyboard and waits for its ACK (0xFA)
 */
static void keyboard_send(uint8_t data) {
    ps2_wait_write();
    outportb(KBD_IN, data);
    if(ps2_wait_read())
        inportb(KBD_IN);
}

void keyboard_init() {
    disable_int();
    
    // Disable both ports while configuring, so no byte gets mixed with the replies
    ps2_command(0xAD);
    ps2_command(0xA7);
    ps2_flush();
    
    // The configuration byte was never set: whatever the BIOS/bootloader left was used.
    // If a pending key byte was read as configuration (mouse_init used to do it),
    // the keyboard ended up disabled and no input worked at all
    uint8_t config = ps2_read_config();
    config |= 0x01;     // keyboard interrupt (IRQ1)
    config |= 0x40;     // translation to scan code set 1, which keycode_of expects
    config &= ~0x10;    // keyboard clock enabled
    ps2_write_config(config);
    
    // Enable the keyboard port and the keyboard itself
    ps2_command(0xAE);
    keyboard_send(0xF6);    // default parameters (scan code set 2, translated to set 1)
    keyboard_send(0xF4);    // enable scanning
    ps2_flush();
    
    install_ir(33, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &keyboard_irq);
    irq_set_name(33, "keyboard");
    enable_int();
}

/*
 * Events for programs (the keyboard input device, a channel): the physical key (Linux key codes,
 * kernel/include/shared/input.h), pressed / released / repeated. No characters: the
 * programs have the keymap (lib/libinput/keymap.c)
 */
static uint8_t ev_extended = 0;     // the previous byte was 0xE0 (the copy of the events)
static uint8_t ev_skip = 0;         // bytes left of the Pause sequence (E1 1D 45 E1 9D C5)
static uint8_t key_down[32];        // pressed keys (bit per key code): repeats get value 2
static uint8_t shift = 0, ctrl = 0, alt = 0, meta = 0;

/**
 * Scan code (set 1, without the release bit) to a key code; 0 if unknown
 */
static uint16_t keycode_of(uint8_t code, int ext) {
    if(!ext)
        return (code >= 1 && code <= 0x58 && code != 0x54 && code != 0x55 && code != 0x56) ? code : 0;
    switch(code) {
        case 0x1C: return 96;   // keypad Enter
        case 0x1D: return 97;   // right Ctrl
        case 0x35: return 98;   // keypad /
        case 0x37: return 99;   // Print Screen
        case 0x38: return 100;  // right Alt
        case 0x47: return 102;  // Home
        case 0x48: return 103;  // Up
        case 0x49: return 104;  // Page Up
        case 0x4B: return 105;  // Left
        case 0x4D: return 106;  // Right
        case 0x4F: return 107;  // End
        case 0x50: return 108;  // Down
        case 0x51: return 109;  // Page Down
        case 0x52: return 110;  // Insert
        case 0x53: return 111;  // Delete
        case 0x5B: return 125;  // left Windows
        case 0x5C: return 126;  // right Windows
        case 0x5D: return 127;  // Menu
    }
    return 0;   // also the fake shifts (E0 2A, E0 36) of some keys
}

/**
 * Modifier keys held now (INPUT_MOD_*: 1 Shift, 2 Ctrl, 4 Alt, 8 Windows)
 */
uint32_t keyboard_mods() {
    return (shift ? 1 : 0) | (ctrl ? 2 : 0) | (alt ? 4 : 0) | (meta ? 8 : 0);
}

/**
 * Handles a byte coming from the keyboard (also called by the mouse driver when it
 * finds a keyboard byte while emptying the controller buffer)
 */
void keyboard_handle_scancode(uint8_t scancode) {
    uint16_t keycode = 0;
    int release = scancode & 0x80;
    if(ev_skip) {
        // Pause has no release of its own: a press and a release at the end
        if(--ev_skip == 0) {
            input_report(INPUT_DEV_KEYBOARD, EV_KEY, 119, 1, 0);
            input_report(INPUT_DEV_KEYBOARD, EV_KEY, 119, 0, 0);
            input_sync(INPUT_DEV_KEYBOARD);
        }
        return;
    } else if(scancode == 0xE1) {
        ev_skip = 5;
        return;
    } else if(scancode == 0xE0) {
        ev_extended = 1;
    } else {
        keycode = keycode_of(scancode & 0x7F, ev_extended);
        ev_extended = 0;
    }
    // The modifiers held (INPUT_MSG_INFO); characters are made by the programs
    if(keycode == 42 || keycode == 54)
        shift = !release;
    if(keycode == 29 || keycode == 97)
        ctrl = !release;
    if(keycode == 56 || keycode == 100)
        alt = !release;
    if(keycode == 125 || keycode == 126)
        meta = !release;
    if(keycode) {
        int bit = key_down[keycode / 8] & (1 << (keycode % 8));
        int value = release ? 0 : (bit ? 2 : 1);
        if(release)
            key_down[keycode / 8] &= ~(1 << (keycode % 8));
        else
            key_down[keycode / 8] |= 1 << (keycode % 8);
        input_report(INPUT_DEV_KEYBOARD, EV_KEY, keycode, value, 0);
        input_sync(INPUT_DEV_KEYBOARD);
    }
}

void keyboard_read_key() {
    uint8_t status = inportb(KBD_CHECK);
    // Bit 5 set means the byte comes from the mouse: leave it to the mouse handler
    if((status & 0x01) && !(status & 0x20)) {
        keyboard_handle_scancode(inportb(KBD_IN));
    }
}



void keyboard_set_leds(int num, int capslock, int scroll) {
    uint8_t cmd = 0;
    cmd = (scroll) ? (cmd | 1) : (cmd & 1);
    cmd = (num) ? (cmd | 2) : (cmd & 2);
    cmd = (capslock) ? (cmd | 4) : (cmd & 4);
    outportb(KBD_IN, 0xED);
    outportb(KBD_IN, cmd);
}
