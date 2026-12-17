#ifndef KEYMAP_H
#define KEYMAP_H

#include <types.h>

/*
 * Keys to characters, in the program (lib/libinput/keymap.c): the kernel gives only key
 * codes (kernel/include/shared/input.h). US QWERTY layout.
 *
 *   keymap_t km = {0};
 *   // for every EV_KEY event of the keyboard (an input channel):
 *   keymap_update(&km, ev.code, ev.value);
 *   char b[8];
 *   int n = keymap_bytes(&km, ev.code, ev.value, b);   // what a terminal sends
 *
 * keymap_char gives one code per key: a character, Ctrl+letter 1..26, '\n' for
 * Enter, '\b' for Backspace, 27 for Esc, KEY_UP... (unistd.h) for the keys
 * without a character; it is what the compositor puts in gui_event_t.ch.
 * keymap_bytes gives the bytes a VT100 terminal sends for the key: "\r" for
 * Enter, DEL for Backspace, escape sequences for the arrows and F1..F12, ESC
 * before the character with Alt.
 */

typedef struct keymap {
    uint32_t mods;      // INPUT_MOD_* held
    int caps;           // Caps Lock is on
    int lshift, rshift, lctrl, rctrl, lalt, ralt, lmeta, rmeta;
} keymap_t;

// Follows the modifier keys (and Caps Lock) of an EV_KEY event; returns km->mods
uint32_t keymap_update(keymap_t *km, uint16_t code, int32_t value);
// The code of a pressed key (value 1 or 2) with the modifiers of km; 0 if none
uint32_t keymap_char(const keymap_t *km, uint16_t code);
// The same from a set of modifiers (INPUT_MOD_*) and Caps Lock
uint32_t keymap_char_mods(uint16_t code, uint32_t mods, int caps);
// The bytes for a terminal (at most 8); returns their number, 0 if none
int keymap_bytes(const keymap_t *km, uint16_t code, int32_t value, char *out);
int keymap_bytes_mods(uint16_t code, uint32_t mods, int caps, char *out);

#endif
