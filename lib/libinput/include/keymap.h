#ifndef KEYMAP_H
#define KEYMAP_H

#include <types.h>
#include <keys.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Keys to characters, in the program (lib/libinput/keymap.c): the kernel gives only key
 * codes (kernel/include/shared/input.h), the physical keys. The keymap turns them into
 * Unicode characters through keyboard layouts (groups), like XKB:
 *
 *   keymap_t km;
 *   keymap_init(&km);                                  // /config/input/keyboard.cfg
 *   // for every EV_KEY event of the keyboard (an input channel):
 *   keymap_update(&km, ev.code, ev.value);
 *   uint32_t c = keymap_char(&km, ev.code);            // a GUI program's character
 *   char b[KEYMAP_BYTES_MAX];
 *   int n = keymap_bytes(&km, ev.code, ev.value, b);   // what a terminal sends
 *
 * A layout has up to four levels per key: plain, Shift, AltGr, AltGr+Shift. AltGr is
 * the right Alt in layouts that have a third level (then it is not INPUT_MOD_ALT).
 * Caps Lock works like Shift on the keys whose two levels are a lower / upper case
 * pair (also Cyrillic). Num Lock: the keypad gives digits (Shift: the cursor keys).
 * The active layout is switched by a key chord (KEYMAP_TOGGLE_*, Alt+Shift by
 * default): keymap_update sets km->changed then.
 *
 * keymap_char gives one code per key: a Unicode character, Ctrl+letter 1..26 (the
 * Latin letter of the key in every layout, so Ctrl+C is 3 also in Ukrainian), '\n'
 * for Enter, '\b' for Backspace, 27 for Esc, KEY_UP... (keys.h, above Unicode)
 * for the keys without a character; it is what the compositor puts in
 * gui_event_t.ch. keymap_is_text tells the characters to insert in a text.
 * keymap_bytes gives the bytes a VT100 terminal sends for the key: the character in
 * UTF-8, "\r" for Enter, DEL for Backspace, escape sequences for the arrows and
 * F1..F12, ESC before the character with Alt.
 *
 * A zeroed keymap_t works too: the US layout only, Num Lock off, no switching.
 *
 * /config/input/keyboard.cfg (lines, '#' comments):
 *   layouts us,ua          the layouts in switching order (keymap_layout_names)
 *   toggle alt_shift       alt_shift, ctrl_shift, win_space or none
 *   numlock on             Num Lock at start (on / off)
 */

#define KEYMAP_CONFIG       "/config/input/keyboard.cfg"
#define KEYMAP_MAX_GROUPS   4
#define KEYMAP_BYTES_MAX    8   // the most bytes keymap_bytes writes

#define KEYMAP_TOGGLE_NONE       0
#define KEYMAP_TOGGLE_ALT_SHIFT  1  // Alt+Shift (pressed and released alone)
#define KEYMAP_TOGGLE_CTRL_SHIFT 2  // Ctrl+Shift (the same)
#define KEYMAP_TOGGLE_WIN_SPACE  3  // Windows+Space

typedef struct keymap {
    uint32_t mods;      // INPUT_MOD_* held (AltGr does not count as Alt)
    int caps;           // Caps Lock is on
    int num;            // Num Lock is on
    int altgr;          // AltGr (level 3) held
    int lshift, rshift, lctrl, rctrl, lalt, ralt, lmeta, rmeta;
    int groups[KEYMAP_MAX_GROUPS];  // layouts (index of keymap_layout_names), in order
    int ngroups;        // 0 = only the US layout
    int group;          // the active one (index of groups)
    int toggle;         // KEYMAP_TOGGLE_*
    int chord;          // the toggle chord is held and no other key came since
    uint16_t swallow;   // the key of the chord (Win+Space): gives no character
    int changed;        // set when the group changed; the program clears it
} keymap_t;

// Defaults (US, Num Lock on, Alt+Shift), then /config/input/keyboard.cfg if there is one
void keymap_init(keymap_t *km);
// Reads a configuration file over km; 0, or -1 if it can't be read
int keymap_load(keymap_t *km, const char *path);
// Applies one "key value" setting ("layouts", "toggle", "numlock"); 0, or -1 if unknown
int keymap_set(keymap_t *km, const char *key, const char *value);

// Follows the modifier keys, the locks and the layout switch of an EV_KEY event;
// returns km->mods
uint32_t keymap_update(keymap_t *km, uint16_t code, int32_t value);
// No key held any more (keys released while another session had the keyboard never
// came); the layout and Caps / Num Lock stay. Returns km->mods (0)
uint32_t keymap_release_all(keymap_t *km);
// The code of a pressed key (value 1 or 2) with the state of km; 0 if none
uint32_t keymap_char(const keymap_t *km, uint16_t code);
// The bytes for a terminal (at most KEYMAP_BYTES_MAX); returns their number, 0 if none
int keymap_bytes(const keymap_t *km, uint16_t code, int32_t value, char *out);

// The same in the US layout from a set of modifiers (INPUT_MOD_*) and Caps Lock, Num
// Lock off: what a key is called in shortcuts (gui_menu, gui_menubar)
uint32_t keymap_char_mods(uint16_t code, uint32_t mods, int caps);
int keymap_bytes_mods(uint16_t code, uint32_t mods, int caps, char *out);

// Layouts: the active one, by index of km->groups; 0, or -1 if out of range
int keymap_set_group(keymap_t *km, int group);
int keymap_group_count(const keymap_t *km);
// Short name of a group for a panel ("EN", "UA"), and its layout name ("us", "ua")
const char *keymap_group_label(const keymap_t *km, int group);
const char *keymap_group_name(const keymap_t *km, int group);
// The built-in layouts (NULL after the last)
const char *keymap_layout_name(int index);

// A character to put in a text: not a control code, KEY_* or a surrogate
int keymap_is_text(uint32_t c);
// UTF-8 of a code point (1-4 bytes; 0 if not a character)
int keymap_utf8(uint32_t c, char *out);

#ifdef __cplusplus
}
#endif

#endif
