/*
 * Keys to characters and terminal bytes through keyboard layouts
 * (lib/libinput/include/keymap.h)
 */

#include <types.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <input.h>
#include <keymap.h>

/*
 * A layout: the characters of the keys that type something, four levels each
 * (plain, Shift, AltGr, AltGr+Shift; 0 = the level below it). Keys a layout
 * leaves out (all zero) are those of the US layout. The tables follow XKB's
 * "us" (with pc's <LSGT>) and "ua" (the default "unicode" variant)
 */
#define LAYOUT_KEYS (KC_102ND + 1)

typedef struct {
    const char *name;           // "us"
    const char *label;          // "EN": for a panel
    int altgr;                  // the right Alt is AltGr
    uint32_t keys[LAYOUT_KEYS][4];
} layout_t;

static const layout_t layouts[] = {
    {"us", "EN", 0, {
        [KC_GRAVE] = {'`', '~'},
        [KC_1] = {'1', '!'}, [KC_2] = {'2', '@'}, [KC_3] = {'3', '#'}, [KC_4] = {'4', '$'},
        [KC_5] = {'5', '%'}, [KC_6] = {'6', '^'}, [KC_7] = {'7', '&'}, [KC_8] = {'8', '*'},
        [KC_9] = {'9', '('}, [KC_0] = {'0', ')'}, [KC_MINUS] = {'-', '_'}, [KC_EQUAL] = {'=', '+'},
        [KC_Q] = {'q', 'Q'}, [KC_W] = {'w', 'W'}, [KC_E] = {'e', 'E'}, [KC_R] = {'r', 'R'},
        [KC_T] = {'t', 'T'}, [KC_Y] = {'y', 'Y'}, [KC_U] = {'u', 'U'}, [KC_I] = {'i', 'I'},
        [KC_O] = {'o', 'O'}, [KC_P] = {'p', 'P'}, [KC_LEFTBRACE] = {'[', '{'},
        [KC_RIGHTBRACE] = {']', '}'}, [KC_BACKSLASH] = {'\\', '|'},
        [KC_A] = {'a', 'A'}, [KC_S] = {'s', 'S'}, [KC_D] = {'d', 'D'}, [KC_F] = {'f', 'F'},
        [KC_G] = {'g', 'G'}, [KC_H] = {'h', 'H'}, [KC_J] = {'j', 'J'}, [KC_K] = {'k', 'K'},
        [KC_L] = {'l', 'L'}, [KC_SEMICOLON] = {';', ':'}, [KC_APOSTROPHE] = {'\'', '"'},
        [KC_102ND] = {'<', '>', '|', 0xA6},
        [KC_Z] = {'z', 'Z'}, [KC_X] = {'x', 'X'}, [KC_C] = {'c', 'C'}, [KC_V] = {'v', 'V'},
        [KC_B] = {'b', 'B'}, [KC_N] = {'n', 'N'}, [KC_M] = {'m', 'M'}, [KC_COMMA] = {',', '<'},
        [KC_DOT] = {'.', '>'}, [KC_SLASH] = {'/', '?'},
    }},
    {"ua", "UA", 1, {
        [KC_GRAVE] = {'\'', 0x2BC, 0x301, '~'},                 // ' ʼ, stress mark
        [KC_1] = {'1', '!', 0xB9}, [KC_2] = {'2', '"', 0xB2, 0x2019},
        [KC_3] = {'3', 0x2116, 0xA7, 0x20B4},                   // № § ₴
        [KC_4] = {'4', ';', '$', 0x20AC}, [KC_5] = {'5', '%', 0xB0},
        [KC_6] = {'6', ':', '<'}, [KC_7] = {'7', '?', '>'}, [KC_8] = {'8', '*', 0x2022},
        [KC_9] = {'9', '(', '[', '{'}, [KC_0] = {'0', ')', ']', '}'},
        [KC_MINUS] = {'-', '_', 0x2014, 0x2013}, [KC_EQUAL] = {'=', '+', 0x2260, 0xB1},
        [KC_Q] = {0x439, 0x419, 0x458, 0x408},                  // й, ј
        [KC_W] = {0x446, 0x426, 0x45F, 0x40F},                  // ц, џ
        [KC_E] = {0x443, 0x423, 0x45E, 0x40E},                  // у, ў
        [KC_R] = {0x43A, 0x41A, 0xAE},                          // к, ®
        [KC_T] = {0x435, 0x415, 0x451, 0x401},                  // е, ё
        [KC_Y] = {0x43D, 0x41D, 0x45A, 0x40A},                  // н, њ
        [KC_U] = {0x433, 0x413}, [KC_I] = {0x448, 0x428},       // г ш
        [KC_O] = {0x449, 0x429}, [KC_P] = {0x437, 0x417},       // щ з
        [KC_LEFTBRACE] = {0x445, 0x425},                        // х
        [KC_RIGHTBRACE] = {0x457, 0x407, 0x44A, 0x42A},         // ї, ъ
        [KC_BACKSLASH] = {0x491, 0x490, '\\', '|'},             // ґ
        [KC_A] = {0x444, 0x424}, [KC_S] = {0x456, 0x406, 0x44B, 0x42B},   // ф, і ы
        [KC_D] = {0x432, 0x412}, [KC_F] = {0x430, 0x410},       // в а
        [KC_G] = {0x43F, 0x41F}, [KC_H] = {0x440, 0x420},       // п р
        [KC_J] = {0x43E, 0x41E},                                // о
        [KC_K] = {0x43B, 0x41B, 0x459, 0x409},                  // л, љ
        [KC_L] = {0x434, 0x414, 0x452, 0x402},                  // д, ђ
        [KC_SEMICOLON] = {0x436, 0x416},                        // ж
        [KC_APOSTROPHE] = {0x454, 0x404, 0x44D, 0x42D},         // є, э
        [KC_102ND] = {'/', '|'},
        [KC_Z] = {0x44F, 0x42F},                                // я
        [KC_X] = {0x447, 0x427, 0x45B, 0x40B},                  // ч, ћ
        [KC_C] = {0x441, 0x421, 0xA9},                          // с, ©
        [KC_V] = {0x43C, 0x41C}, [KC_B] = {0x438, 0x418},       // м и
        [KC_N] = {0x442, 0x422, 0x2122},                        // т, ™
        [KC_M] = {0x44C, 0x42C},                                // ь
        [KC_COMMA] = {0x431, 0x411, 0xAB, 0x201E},              // б, « „
        [KC_DOT] = {0x44E, 0x42E, 0xBB, 0x201C},                // ю, » “
        [KC_SLASH] = {'.', ',', '/', 0x2026},                   // …
    }},
};
#define NLAYOUTS (int) (sizeof(layouts) / sizeof(layouts[0]))

const char *keymap_layout_name(int index) {
    return index >= 0 && index < NLAYOUTS ? layouts[index].name : NULL;
}

static const layout_t *group_layout(const keymap_t *km, int group) {
    if(km->ngroups <= 0)
        return &layouts[0];
    if(group < 0 || group >= km->ngroups)
        group = 0;
    int i = km->groups[group];
    return &layouts[i >= 0 && i < NLAYOUTS ? i : 0];
}

static const layout_t *active(const keymap_t *km) {
    return group_layout(km, km->group);
}

int keymap_group_count(const keymap_t *km) {
    return km->ngroups > 0 ? km->ngroups : 1;
}

const char *keymap_group_label(const keymap_t *km, int group) {
    return group_layout(km, group)->label;
}

const char *keymap_group_name(const keymap_t *km, int group) {
    return group_layout(km, group)->name;
}

int keymap_set_group(keymap_t *km, int group) {
    if(group < 0 || group >= keymap_group_count(km))
        return -1;
    if(km->group != group) {
        km->group = group;
        km->changed = 1;
    }
    // AltGr follows the layout: the right Alt may be Alt in the new one
    keymap_update(km, 0, 0);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Configuration                                                             */
/* ------------------------------------------------------------------------- */

void keymap_init(keymap_t *km) {
    memset(km, 0, sizeof(*km));
    km->ngroups = 1;
    km->groups[0] = 0;
    km->num = 1;
    km->toggle = KEYMAP_TOGGLE_ALT_SHIFT;
    keymap_load(km, KEYMAP_CONFIG);
}

static int layout_index(const char *name, size_t n) {
    for(int i = 0; i < NLAYOUTS; i++)
        if(strlen(layouts[i].name) == n && memcmp(layouts[i].name, name, n) == 0)
            return i;
    return -1;
}

int keymap_set(keymap_t *km, const char *key, const char *value) {
    if(strcmp(key, "layouts") == 0) {
        int groups[KEYMAP_MAX_GROUPS], n = 0;
        const char *p = value;
        while(*p) {
            const char *end = p;
            while(*end && *end != ',' && *end != ' ')
                end++;
            int i = layout_index(p, (size_t) (end - p));
            if(i < 0 && end > p)
                return -1;
            if(i >= 0 && n < KEYMAP_MAX_GROUPS)
                groups[n++] = i;
            p = *end ? end + 1 : end;
        }
        if(n == 0)
            return -1;
        memcpy(km->groups, groups, sizeof(groups));
        km->ngroups = n;
        if(km->group >= n)
            km->group = 0;
        km->changed = 1;
        return 0;
    }
    if(strcmp(key, "toggle") == 0) {
        static const char *names[] = {"none", "alt_shift", "ctrl_shift", "win_space"};
        for(int i = 0; i < 4; i++)
            if(strcmp(value, names[i]) == 0) {
                km->toggle = i;
                return 0;
            }
        return -1;
    }
    if(strcmp(key, "numlock") == 0) {
        if(strcmp(value, "on") != 0 && strcmp(value, "off") != 0)
            return -1;
        km->num = strcmp(value, "on") == 0;
        return 0;
    }
    return -1;
}

int keymap_load(keymap_t *km, const char *path) {
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return -1;
    char buf[1024];
    long n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if(n < 0)
        return -1;
    buf[n] = 0;
    char *line = buf;
    while(line && *line) {
        char *next = strchr(line, '\n');
        if(next)
            *next++ = 0;
        char *hash = strchr(line, '#');
        if(hash)
            *hash = 0;
        // "key value": words split by blanks, trailing blanks dropped
        while(*line == ' ' || *line == '\t')
            line++;
        char *value = line;
        while(*value && *value != ' ' && *value != '\t')
            value++;
        if(*value)
            *value++ = 0;
        while(*value == ' ' || *value == '\t')
            value++;
        size_t len = strlen(value);
        while(len > 0 && (value[len - 1] == ' ' || value[len - 1] == '\t' || value[len - 1] == '\r'))
            value[--len] = 0;
        if(*line)
            keymap_set(km, line, value);
        line = next;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* State                                                                     */
/* ------------------------------------------------------------------------- */

static int is_modifier(uint16_t code) {
    switch(code) {
        case KC_LEFTSHIFT: case KC_RIGHTSHIFT: case KC_LEFTCTRL: case KC_RIGHTCTRL:
        case KC_LEFTALT: case KC_RIGHTALT: case KC_LEFTMETA: case KC_RIGHTMETA:
            return 1;
    }
    return 0;
}

// The modifier keys of the toggle chord held now (without the other modifiers)
static int chord_held(const keymap_t *km, int alt) {
    int shift = km->lshift || km->rshift;
    int ctrl = km->lctrl || km->rctrl;
    int meta = km->lmeta || km->rmeta;
    switch(km->toggle) {
        case KEYMAP_TOGGLE_ALT_SHIFT: return shift && alt && !ctrl && !meta;
        case KEYMAP_TOGGLE_CTRL_SHIFT: return shift && ctrl && !alt && !meta;
    }
    return 0;
}

static void next_group(keymap_t *km) {
    int n = keymap_group_count(km);
    if(n > 1) {
        km->group = (km->group + 1) % n;
        km->changed = 1;
    }
}

uint32_t keymap_update(keymap_t *km, uint16_t code, int32_t value) {
    int down = value != 0;
    int was_chord = km->chord;
    if(code)
        km->swallow = 0;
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
        case KC_NUMLOCK:
            if(value == 1)
                km->num = !km->num;
            break;
    }
    // The right Alt is AltGr in the layouts with a third level
    int altgr_key = active(km)->altgr;
    km->altgr = altgr_key && km->ralt;
    int alt = km->lalt || (km->ralt && !altgr_key);
    km->mods = ((km->lshift || km->rshift) ? INPUT_MOD_SHIFT : 0) |
               ((km->lctrl || km->rctrl) ? INPUT_MOD_CTRL : 0) |
               (alt ? INPUT_MOD_ALT : 0) |
               ((km->lmeta || km->rmeta) ? INPUT_MOD_META : 0);
    if(code == 0)
        return km->mods;

    // Alt+Shift / Ctrl+Shift switch when released with no other key between,
    // so Ctrl+Shift+T and Alt+Shift+Tab stay shortcuts
    if(is_modifier(code)) {
        if(down)
            km->chord = chord_held(km, alt) || (was_chord && value == 2);
        else {
            if(was_chord)
                next_group(km);
            km->chord = 0;
        }
    } else if(down) {
        km->chord = 0;
    }
    // Windows+Space switches at once; the Space gives nothing
    if(km->toggle == KEYMAP_TOGGLE_WIN_SPACE && code == KC_SPACE && down &&
       (km->mods & INPUT_MOD_META) && !(km->mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT))) {
        km->swallow = KC_SPACE;
        if(value == 1)
            next_group(km);
    }
    // A new layout may change what the right Alt is
    if(active(km)->altgr != altgr_key)
        return keymap_update(km, 0, 0);
    return km->mods;
}

uint32_t keymap_release_all(keymap_t *km) {
    km->lshift = km->rshift = km->lctrl = km->rctrl = 0;
    km->lalt = km->ralt = km->lmeta = km->rmeta = 0;
    km->chord = 0;
    km->swallow = 0;
    return keymap_update(km, 0, 0);
}

/* ------------------------------------------------------------------------- */
/* Characters                                                                */
/* ------------------------------------------------------------------------- */

// Whether lo / up are the two cases of a letter (Caps Lock applies to them)
static int case_pair(uint32_t lo, uint32_t up) {
    if(lo >= 'a' && lo <= 'z')
        return up == lo - 32;
    if(lo >= 0xE0 && lo <= 0xFE && lo != 0xF7)          // Latin-1
        return up == lo - 32;
    if(lo >= 0x430 && lo <= 0x44F)                      // Cyrillic а..я
        return up == lo - 32;
    if(lo >= 0x450 && lo <= 0x45F)                      // ѐ..џ (і ї є ...)
        return up == lo - 80;
    if(lo >= 0x460 && lo <= 0x4FF)                      // ґ and the others: pairs
        return (lo & 1) && up == lo - 1;
    return 0;
}

// The character of a key in a layout; 0 if it has none there
static uint32_t layout_char(const layout_t *l, uint16_t code, int shift, int altgr, int caps) {
    if(code >= LAYOUT_KEYS)
        return 0;
    const uint32_t *k = l->keys[code];
    if(!k[0])
        k = layouts[0].keys[code];      // not in the layout: the US key
    if(!k[0])
        return 0;
    int base = altgr && (k[2] || k[3]) ? 2 : 0;
    uint32_t lo = k[base], up = k[base + 1];
    if(!lo)
        lo = up;
    if(!up)
        up = lo;
    if(caps && case_pair(lo, up))
        shift = !shift;
    return shift ? up : lo;
}

// Ctrl+key: the control code of the US key (also in other layouts); 0 if none,
// 0x100 for NUL (Ctrl+Space, Ctrl+@: told apart from "none")
static uint32_t control_code(uint16_t code) {
    if(code == KC_SPACE)
        return 0x100;
    uint32_t c = layout_char(&layouts[0], code, 0, 0, 0);
    if(c >= 'a' && c <= 'z')
        return c - 'a' + 1;
    switch(c) {
        case '2': return 0x100;
        case '[': case '3': return 27;
        case '\\': case '4': return 28;
        case ']': case '5': return 29;
        case '6': return 30;
        case '-': case '/': case '7': return 31;
        case '8': return 127;
    }
    return 0;
}

/*
 * The code of a key: 0x100 is NUL (Ctrl+Space; nothing as a character).
 * l: the layout, num: Num Lock
 */
static uint32_t key_code(const layout_t *l, uint16_t code, uint32_t mods, int altgr, int caps, int num) {
    int shift = (mods & INPUT_MOD_SHIFT) != 0;
    // The keypad: digits with Num Lock (Shift: the cursor keys, like Windows)
    if(num && !shift) {
        switch(code) {
            case KC_KP0: return '0';
            case KC_KP1: return '1';
            case KC_KP2: return '2';
            case KC_KP3: return '3';
            case KC_KP4: return '4';
            case KC_KP5: return '5';
            case KC_KP6: return '6';
            case KC_KP7: return '7';
            case KC_KP8: return '8';
            case KC_KP9: return '9';
            case KC_KPDOT: return '.';
        }
    }
    switch(code) {
        case KC_ESC: return 27;
        case KC_BACKSPACE: return '\b';
        case KC_TAB: return '\t';
        case KC_ENTER: case KC_KPENTER: return '\n';
        case KC_UP: case KC_KP8: return KEY_UP;
        case KC_DOWN: case KC_KP2: return KEY_DOWN;
        case KC_LEFT: case KC_KP4: return KEY_LEFT;
        case KC_RIGHT: case KC_KP6: return KEY_RIGHT;
        case KC_HOME: case KC_KP7: return KEY_HOME;
        case KC_END: case KC_KP1: return KEY_END;
        case KC_DELETE: case KC_KPDOT: return KEY_DELETE;
        case KC_PAGEUP: case KC_KP9: return KEY_PGUP;
        case KC_PAGEDOWN: case KC_KP3: return KEY_PGDN;
        case KC_KP0: case KC_KP5: return 0;
        case KC_KPSLASH: return '/';
        case KC_KPASTERISK: return '*';
        case KC_KPMINUS: return '-';
        case KC_KPPLUS: return '+';
        case KC_KPEQUAL: return '=';
        case KC_KPCOMMA: case KC_KPJPCOMMA: return ',';
    }
    if(mods & INPUT_MOD_CTRL) {
        uint32_t c = control_code(code);
        if(c)
            return c;
    }
    if(code == KC_SPACE)
        return ' ';
    return layout_char(l, code, shift, altgr, caps);
}

uint32_t keymap_char_mods(uint16_t code, uint32_t mods, int caps) {
    uint32_t c = key_code(&layouts[0], code, mods, 0, caps, 0);
    return c == 0x100 ? 0 : c;
}

uint32_t keymap_char(const keymap_t *km, uint16_t code) {
    if(km->swallow && code == km->swallow)
        return 0;
    uint32_t c = key_code(active(km), code, km->mods, km->altgr, km->caps, km->num);
    return c == 0x100 ? 0 : c;
}

int keymap_is_text(uint32_t c) {
    return c >= 0x20 && c != 0x7F && !(c >= 0x80 && c < 0xA0) &&
           !(c >= 0xD800 && c < 0xE000) && c <= 0x10FFFF;
}

int keymap_utf8(uint32_t c, char *out) {
    if(c < 0x80) {
        out[0] = (char) c;
        return 1;
    }
    if(c < 0x800) {
        out[0] = (char) (0xC0 | c >> 6);
        out[1] = (char) (0x80 | (c & 0x3F));
        return 2;
    }
    if(c >= 0xD800 && c < 0xE000)
        return 0;
    if(c < 0x10000) {
        out[0] = (char) (0xE0 | c >> 12);
        out[1] = (char) (0x80 | ((c >> 6) & 0x3F));
        out[2] = (char) (0x80 | (c & 0x3F));
        return 3;
    }
    if(c <= 0x10FFFF) {
        out[0] = (char) (0xF0 | c >> 18);
        out[1] = (char) (0x80 | ((c >> 12) & 0x3F));
        out[2] = (char) (0x80 | ((c >> 6) & 0x3F));
        out[3] = (char) (0x80 | (c & 0x3F));
        return 4;
    }
    return 0;
}

static int bytes_of(uint32_t c, uint16_t code, uint32_t mods, char *out) {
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
        case KC_INSERT: s = "\x1b[2~"; break;
        case KC_KP0: if(c == 0) s = "\x1b[2~"; break;     // Insert without Num Lock
    }
    if(s == NULL) {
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
                if(c == 0x100)
                    out[n++] = 0;
                else
                    n += keymap_utf8(c, out + n);
                return n;
            }
        }
    }
    int n = strlen((char *) s);
    memcpy(out, s, n);
    return n;
}

int keymap_bytes_mods(uint16_t code, uint32_t mods, int caps, char *out) {
    return bytes_of(key_code(&layouts[0], code, mods, 0, caps, 0), code, mods, out);
}

int keymap_bytes(const keymap_t *km, uint16_t code, int32_t value, char *out) {
    if(value == 0 || (km->swallow && code == km->swallow))
        return 0;
    uint32_t c = key_code(active(km), code, km->mods, km->altgr, km->caps, km->num);
    return bytes_of(c, code, km->mods, out);
}
