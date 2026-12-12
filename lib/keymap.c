/*
 * Keys to characters and terminal bytes, US QWERTY (include/lib/keymap.h)
 */

#include <types.h>
#include <lib/string.h>
#include <lib/unistd.h>
#include <lib/input.h>
#include <lib/keymap.h>

// Key codes 0..57 (KC_ESC .. KC_SPACE)
static const char plain[58] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b', '\t',
    'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' '
};

static const char shifted[58] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b', '\t',
    'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
    'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' '
};

uint32_t keymap_update(keymap_t *km, uint16_t code, int32_t value) {
    int down = value != 0;
    switch(code) {
        case KC_LEFTSHIFT: km->lshift = down; break;
        case KC_RIGHTSHIFT: km->rshift = down; break;
        case KC_LEFTCTRL: km->lctrl = down; break;
        case KC_RIGHTCTRL: km->rctrl = down; break;
        case KC_LEFTALT: km->lalt = down; break;
        case KC_RIGHTALT: km->ralt = down; break;
        case KC_LEFTMETA: km->lmeta = down; break;
        case KC_RIGHTMETA: km->rmeta = down; break;
        case KC_CAPSLOCK:
            if(value == 1)
                km->caps = !km->caps;
            break;
    }
    km->mods = ((km->lshift || km->rshift) ? INPUT_MOD_SHIFT : 0) |
               ((km->lctrl || km->rctrl) ? INPUT_MOD_CTRL : 0) |
               ((km->lalt || km->ralt) ? INPUT_MOD_ALT : 0) |
               ((km->lmeta || km->rmeta) ? INPUT_MOD_META : 0);
    return km->mods;
}

// 0x100 is Ctrl+Space (NUL for a terminal, nothing as a character)
static uint32_t raw_char(uint16_t code, uint32_t mods, int caps) {
    switch(code) {
        // The cursor keys, also those of the keypad (no Num Lock)
        case KC_UP: case KC_KP8: return KEY_UP;
        case KC_DOWN: case KC_KP2: return KEY_DOWN;
        case KC_LEFT: case KC_KP4: return KEY_LEFT;
        case KC_RIGHT: case KC_KP6: return KEY_RIGHT;
        case KC_HOME: case KC_KP7: return KEY_HOME;
        case KC_END: case KC_KP1: return KEY_END;
        case KC_DELETE: case KC_KPDOT: return KEY_DELETE;
        case KC_PAGEUP: case KC_KP9: return KEY_PGUP;
        case KC_PAGEDOWN: case KC_KP3: return KEY_PGDN;
        case KC_KPENTER: return '\n';
        case KC_KPSLASH: return '/';
        case KC_KPMINUS: return '-';
        case KC_KPPLUS: return '+';
    }
    if(code >= sizeof(plain))
        return 0;
    char c = plain[code];
    int letter = c >= 'a' && c <= 'z';
    int shift = (mods & INPUT_MOD_SHIFT) != 0;
    if(letter && caps)
        shift = !shift;
    if(shift)
        c = shifted[code];
    if(mods & INPUT_MOD_CTRL) {
        // Ctrl+letter: 1..26 (Ctrl+C 3, Ctrl+D 4), and the usual others
        if(letter)
            return (c | 0x20) - 'a' + 1;
        switch(c) {
            case ' ': case '@': case '2': return 0x100;    // NUL: told apart from "none"
            case '[': case '3': return 27;
            case '\\': case '4': return 28;
            case ']': case '5': return 29;
            case '^': case '6': return 30;
            case '_': case '-': case '/': case '7': return 31;
        }
    }
    return (uint8_t) c;
}

uint32_t keymap_char_mods(uint16_t code, uint32_t mods, int caps) {
    uint32_t c = raw_char(code, mods, caps);
    return c == 0x100 ? 0 : c;
}

uint32_t keymap_char(const keymap_t *km, uint16_t code) {
    return keymap_char_mods(code, km->mods, km->caps);
}

int keymap_bytes_mods(uint16_t code, uint32_t mods, int caps, char *out) {
    const char *s = NULL;
    switch(code) {
        case KC_F1: s = "\x1bOP"; break;
        case KC_F2: s = "\x1bOQ"; break;
        case KC_F3: s = "\x1bOR"; break;
        case KC_F4: s = "\x1bOS"; break;
        case KC_F5: s = "\x1b[15~"; break;
        case KC_F6: s = "\x1b[17~"; break;
        case KC_F7: s = "\x1b[18~"; break;
        case KC_F8: s = "\x1b[19~"; break;
        case KC_F9: s = "\x1b[20~"; break;
        case KC_F10: s = "\x1b[21~"; break;
        case KC_F11: s = "\x1b[23~"; break;
        case KC_F12: s = "\x1b[24~"; break;
        case KC_INSERT: case KC_KP0: s = "\x1b[2~"; break;
    }
    if(s == NULL) {
        uint32_t c = raw_char(code, mods, caps);
        switch(c) {
            case 0: return 0;
            case KEY_UP: s = "\x1b[A"; break;
            case KEY_DOWN: s = "\x1b[B"; break;
            case KEY_RIGHT: s = "\x1b[C"; break;
            case KEY_LEFT: s = "\x1b[D"; break;
            case KEY_HOME: s = "\x1b[H"; break;
            case KEY_END: s = "\x1b[F"; break;
            case KEY_DELETE: s = "\x1b[3~"; break;
            case KEY_PGUP: s = "\x1b[5~"; break;
            case KEY_PGDN: s = "\x1b[6~"; break;
            case '\n': s = "\r"; break;
            case '\b': s = "\x7f"; break;
            default: {
                int n = 0;
                if(mods & INPUT_MOD_ALT)
                    out[n++] = 27;
                out[n++] = (char) (c == 0x100 ? 0 : c);
                return n;
            }
        }
    }
    int n = strlen((char *) s);
    memcpy(out, s, n);
    return n;
}

int keymap_bytes(const keymap_t *km, uint16_t code, int32_t value, char *out) {
    if(value == 0)
        return 0;
    return keymap_bytes_mods(code, km->mods, km->caps, out);
}
