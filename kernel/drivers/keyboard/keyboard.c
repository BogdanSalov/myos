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
#include <kmsg.h>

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
#define REPEAT_MAX_MS 1100          // the longest delay before the first repeat is 1 s
static uint8_t shift = 0, ctrl = 0, alt = 0, meta = 0;

/**
 * Scan code (set 1, without the release bit) to a key code (Linux numbers,
 * kernel/include/shared/input.h); 0 if unknown. The layout (which character a
 * key gives) is the programs' business: this only names the physical key
 */
static uint16_t keycode_of(uint8_t code, int ext) {
    if(!ext) {
        // 0x01..0x53 and F11/F12 have the same numbers as the key codes
        if((code >= 0x01 && code <= 0x53) || code == 0x57 || code == 0x58)
            return code;
        switch(code) {
            case 0x54: return KC_SYSRQ;     // Alt+Print Screen
            case 0x56: return KC_102ND;     // ISO keyboards: the key left of Z
            case 0x59: return KC_KPEQUAL;
            case 0x70: return KC_KATAKANAHIRAGANA;
            case 0x73: return KC_RO;        // JIS \ _, ABNT2 / ?
            case 0x79: return KC_HENKAN;
            case 0x7B: return KC_MUHENKAN;
            case 0x7D: return KC_YEN;
            case 0x7E: return KC_KPCOMMA;   // ABNT2 keypad .
        }
        return 0;
    }
    switch(code) {
        case 0x10: return KC_PREVIOUSSONG;
        case 0x19: return KC_NEXTSONG;
        case 0x1C: return KC_KPENTER;
        case 0x1D: return KC_RIGHTCTRL;
        case 0x20: return KC_MUTE;
        case 0x21: return KC_CALC;
        case 0x22: return KC_PLAYPAUSE;
        case 0x24: return KC_STOPCD;
        case 0x2E: return KC_VOLUMEDOWN;
        case 0x30: return KC_VOLUMEUP;
        case 0x32: return KC_HOMEPAGE;
        case 0x35: return KC_KPSLASH;
        case 0x37: return KC_SYSRQ;     // Print Screen
        case 0x38: return KC_RIGHTALT;
        case 0x46: return KC_PAUSE;     // Ctrl+Break
        case 0x47: return KC_HOME;
        case 0x48: return KC_UP;
        case 0x49: return KC_PAGEUP;
        case 0x4B: return KC_LEFT;
        case 0x4D: return KC_RIGHT;
        case 0x4F: return KC_END;
        case 0x50: return KC_DOWN;
        case 0x51: return KC_PAGEDOWN;
        case 0x52: return KC_INSERT;
        case 0x53: return KC_DELETE;
        case 0x5B: return KC_LEFTMETA;
        case 0x5C: return KC_RIGHTMETA;
        case 0x5D: return KC_COMPOSE;   // Menu
        case 0x5E: return KC_POWER;
        case 0x5F: return KC_SLEEP;
        case 0x63: return KC_WAKEUP;
        case 0x65: return KC_SEARCH;
        case 0x66: return KC_BOOKMARKS;
        case 0x67: return KC_REFRESH;
        case 0x68: return KC_STOP;
        case 0x69: return KC_FORWARD;
        case 0x6A: return KC_BACK;
        case 0x6B: return KC_COMPUTER;
        case 0x6C: return KC_MAIL;
        case 0x6D: return KC_MEDIA;
        // Fn+F1..F12 of laptops. Fn itself is not seen: the embedded controller
        // sends a plain F key or one of these. There is no standard for them:
        // these are Acer's (the numbers of udev's 60-keyboard.hwdb)
        case 0x06: case 0x55: case 0x56: return KC_WLAN;
        case 0x0A: return KC_MICMUTE;
        case 0x25: return KC_HELP;
        case 0x26: return KC_SETUP;
        case 0x27: return KC_BATTERY;
        case 0x29: return KC_SWITCHVIDEOMODE;
        case 0x4E: case 0x6E: return KC_BRIGHTNESSUP;
        case 0x6F: return KC_BRIGHTNESSDOWN;
        case 0x54: case 0x57: case 0x58: return KC_BLUETOOTH;
        case 0x71: return KC_F22;
        case 0x72: return KC_F23;
        case 0x73: return KC_PROG2;
        case 0x74: return KC_PROG1;
    }
    return 0;   // also the fake shifts (E0 2A, E0 36) of some keys
}

/**
 * Names an unknown key in the log, once: the way to learn what a laptop's Fn
 * keys send
 */
static void unknown_scancode(uint8_t code, int ext) {
    static uint8_t seen[2][16];
    // The controller's own bytes, and the fake shifts around some E0 keys
    if(code == 0 || (ext && (code == 0x2A || code == 0x36)))
        return;
    if(seen[ext][code / 8] & (1 << (code % 8)))
        return;
    seen[ext][code / 8] |= 1 << (code % 8);
    printk(KERN_INFO "keyboard: unknown scan code %s%02x\n", ext ? "e0 " : "", code);
}

/**
 * 1: this press of a key that is down is a new one, its release never came
 * (the firmware sends none for some Fn keys). The keyboard repeats only the
 * last key pressed, and at least every REPEAT_MAX_MS
 */
static int release_lost(uint16_t keycode) {
    static uint16_t last;
    static uint32_t last_ms;
    uint32_t now = get_total_ticks();
    int lost = keycode != last || now - last_ms > REPEAT_MAX_MS;
    last = keycode;
    last_ms = now;
    return lost;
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
            input_report(INPUT_DEV_KEYBOARD, EV_KEY, KC_PAUSE, 1, 0);
            input_report(INPUT_DEV_KEYBOARD, EV_KEY, KC_PAUSE, 0, 0);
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
        if(!keycode && !release)
            unknown_scancode(scancode, ev_extended);
        ev_extended = 0;
    }
    // The modifiers held (INPUT_MSG_INFO); characters are made by the programs
    if(keycode == KC_LEFTSHIFT || keycode == KC_RIGHTSHIFT)
        shift = !release;
    if(keycode == KC_LEFTCTRL || keycode == KC_RIGHTCTRL)
        ctrl = !release;
    if(keycode == KC_LEFTALT || keycode == KC_RIGHTALT)
        alt = !release;
    if(keycode == KC_LEFTMETA || keycode == KC_RIGHTMETA)
        meta = !release;
    if(keycode) {
        int bit = key_down[keycode / 8] & (1 << (keycode % 8));
        int value = release ? 0 : (bit ? 2 : 1);
        if(!release && release_lost(keycode) && bit) {
            input_report(INPUT_DEV_KEYBOARD, EV_KEY, keycode, 0, 0);
            input_sync(INPUT_DEV_KEYBOARD);
            value = 1;
        }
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
