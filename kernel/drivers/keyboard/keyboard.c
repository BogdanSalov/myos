/*
 * The PS/2 keyboard: scan codes to the events of the keyboard input device
 * (the bytes come from kernel/drivers/input/i8042.c)
 */

#include <arch/x86_64/clock.h>
#include <drivers/i8042.h>
#include <drivers/input.h>
#include <drivers/keyboard.h>
#include <kmsg.h>
#include <shared/input.h>

#define KEYBOARD_DEFAULTS   0xF6    // scan code set 2 (the controller translates it to set 1)
#define KEYBOARD_ENABLE     0xF4

void keyboard_setup() {
    // Without an answer the interrupt is still wanted: some embedded controllers
    // send keys but do not acknowledge commands
    if(i8042_send(I8042_KEYBOARD, KEYBOARD_DEFAULTS) < 0 || i8042_send(I8042_KEYBOARD, KEYBOARD_ENABLE) < 0)
        printk(KERN_INFO "keyboard: PS/2, no answer to the commands\n");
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

static int is_down(uint16_t keycode) {
    return (key_down[keycode / 8] >> (keycode % 8)) & 1;
}

/**
 * Modifier keys held now (INPUT_MOD_*); one is held until both its keys are up
 */
uint32_t keyboard_mods() {
    return (is_down(KC_LEFTSHIFT) || is_down(KC_RIGHTSHIFT) ? INPUT_MOD_SHIFT : 0) |
           (is_down(KC_LEFTCTRL) || is_down(KC_RIGHTCTRL) ? INPUT_MOD_CTRL : 0) |
           (is_down(KC_LEFTALT) || is_down(KC_RIGHTALT) ? INPUT_MOD_ALT : 0) |
           (is_down(KC_LEFTMETA) || is_down(KC_RIGHTMETA) ? INPUT_MOD_META : 0);
}

static void report_key(uint16_t keycode, int value) {
    input_report(INPUT_DEV_KEYBOARD, EV_KEY, keycode, value, 0);
    input_sync(INPUT_DEV_KEYBOARD);
}

static void key_event(uint16_t keycode, int release) {
    uint8_t bit = 1 << (keycode % 8);
    if(release) {
        key_down[keycode / 8] &= ~bit;
        report_key(keycode, 0);
        return;
    }
    int repeat = is_down(keycode);
    if(release_lost(keycode) && repeat) {
        report_key(keycode, 0);
        repeat = 0;
    }
    key_down[keycode / 8] |= bit;
    report_key(keycode, repeat ? 2 : 1);
}

/**
 * A byte from the keyboard (with the lock of the controller held)
 */
void keyboard_receive(uint8_t byte) {
    if(ev_skip) {
        // Pause has no release of its own: a press and a release at the end
        if(--ev_skip == 0) {
            report_key(KC_PAUSE, 1);
            report_key(KC_PAUSE, 0);
        }
    } else if(byte == 0xE1) {
        ev_skip = 5;
    } else if(byte == 0xE0) {
        ev_extended = 1;
    } else {
        uint8_t code = byte & 0x7F;
        int release = byte & 0x80;
        uint16_t keycode = keycode_of(code, ev_extended);
        if(keycode)
            key_event(keycode, release);
        else if(!release)
            unknown_scancode(code, ev_extended);
        ev_extended = 0;
    }
}
