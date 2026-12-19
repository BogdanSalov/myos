#ifndef KEYS_H
#define KEYS_H

// Key codes of the keys without a character (tty_readkey, gui messages, keymap.h;
// Ctrl+letter gives 1..26). Above the last Unicode code point (0x10FFFF), so every
// character (tty_readkey decodes UTF-8) is told apart from them
#define KEY_UP      0x110000
#define KEY_DOWN    0x110001
#define KEY_LEFT    0x110002
#define KEY_RIGHT   0x110003
#define KEY_HOME    0x110004
#define KEY_END     0x110005
#define KEY_DELETE  0x110006
#define KEY_PGUP    0x110007
#define KEY_PGDN    0x110008

#endif
