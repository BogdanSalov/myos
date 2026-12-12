#ifndef INPUT_H
#define INPUT_H

#include "../types.h"

/*
 * Input events: /dev/input/keyboard and /dev/input/mouse (shared with the kernel:
 * drivers/input/input.c). The types and codes have the values of Linux evdev.
 *
 *   int fd = open("/dev/input/mouse", "r");
 *   input_event_t ev[16];
 *   long n = read(fd, ev, sizeof(ev)) / sizeof(input_event_t);   // waits for events
 *
 * Every open gets every event from the moment it was opened (its own queue of
 * 256 events; on overflow the queue starts again with EV_SYN / SYN_DROPPED).
 * A read gives whole events and waits until there is at least one, unless
 * INPUTIO_NONBLOCK is on (then -1, EAGAIN). A group of events (a mouse packet,
 * a key) ends with EV_SYN / SYN_REPORT.
 *
 * The kernel gives only key codes: the characters come from a keymap in the
 * program (lib/keymap.h), and terminals (consoled, the compositor's term) turn
 * keys into bytes for their pty. A program can grab a device (INPUTIO_GRAB): then
 * only that open gets the events. The grab ends with the open (close, exit).
 *
 * INPUTIO_REVOKE takes an open away for good: it gets no more events, read fails
 * with ENODEV and poll reports POLLIN | POLLERR. A seat manager (seatd) gives each
 * session its own opens and revokes them when the user switches away.
 *
 * Writing events to an open made with "r+" injects them as if they came from the
 * device (to every open, not to the terminal): tests, virtual input.
 */

typedef struct input_event {
    uint64_t time_ns;       // clock_gettime(CLOCK_MONOTONIC) of the event, in ns
    uint16_t type;          // EV_*
    uint16_t code;          // KC_*, BTN_*, REL_*, SYN_*
    int32_t value;          // keys: 1 pressed, 0 released, 2 repeated; REL_*: the motion
    uint32_t ch;            // 0 from the kernel; the compositor puts the character
                            // of its keymap here for its clients (lib/keymap.h)
    uint32_t reserved;
} input_event_t;

// Types
#define EV_SYN          0x00
#define EV_KEY          0x01
#define EV_REL          0x02

// EV_SYN codes
#define SYN_REPORT      0
#define SYN_DROPPED     3       // events were lost (the queue was full)

// EV_REL codes (REL_Y grows downwards, REL_WHEEL > 0: away from the user,
// REL_HWHEEL > 0: to the right)
#define REL_X           0x00
#define REL_Y           0x01
#define REL_HWHEEL      0x06
#define REL_WHEEL       0x08

// Mouse buttons (EV_KEY)
#define BTN_LEFT        0x110
#define BTN_RIGHT       0x111
#define BTN_MIDDLE      0x112
#define BTN_SIDE        0x113   // the back button (thumb)
#define BTN_EXTRA       0x114   // the forward button

// Key codes (EV_KEY), the physical keys of a US keyboard
#define KC_ESC          1
#define KC_1            2
#define KC_2            3
#define KC_3            4
#define KC_4            5
#define KC_5            6
#define KC_6            7
#define KC_7            8
#define KC_8            9
#define KC_9            10
#define KC_0            11
#define KC_MINUS        12
#define KC_EQUAL        13
#define KC_BACKSPACE    14
#define KC_TAB          15
#define KC_Q            16
#define KC_W            17
#define KC_E            18
#define KC_R            19
#define KC_T            20
#define KC_Y            21
#define KC_U            22
#define KC_I            23
#define KC_O            24
#define KC_P            25
#define KC_LEFTBRACE    26
#define KC_RIGHTBRACE   27
#define KC_ENTER        28
#define KC_LEFTCTRL     29
#define KC_A            30
#define KC_S            31
#define KC_D            32
#define KC_F            33
#define KC_G            34
#define KC_H            35
#define KC_J            36
#define KC_K            37
#define KC_L            38
#define KC_SEMICOLON    39
#define KC_APOSTROPHE   40
#define KC_GRAVE        41
#define KC_LEFTSHIFT    42
#define KC_BACKSLASH    43
#define KC_Z            44
#define KC_X            45
#define KC_C            46
#define KC_V            47
#define KC_B            48
#define KC_N            49
#define KC_M            50
#define KC_COMMA        51
#define KC_DOT          52
#define KC_SLASH        53
#define KC_RIGHTSHIFT   54
#define KC_KPASTERISK   55
#define KC_LEFTALT      56
#define KC_SPACE        57
#define KC_CAPSLOCK     58
#define KC_F1           59
#define KC_F2           60
#define KC_F3           61
#define KC_F4           62
#define KC_F5           63
#define KC_F6           64
#define KC_F7           65
#define KC_F8           66
#define KC_F9           67
#define KC_F10          68
#define KC_NUMLOCK      69
#define KC_SCROLLLOCK   70
#define KC_KP7          71
#define KC_KP8          72
#define KC_KP9          73
#define KC_KPMINUS      74
#define KC_KP4          75
#define KC_KP5          76
#define KC_KP6          77
#define KC_KPPLUS       78
#define KC_KP1          79
#define KC_KP2          80
#define KC_KP3          81
#define KC_KP0          82
#define KC_KPDOT        83
#define KC_F11          87
#define KC_F12          88
#define KC_KPENTER      96
#define KC_RIGHTCTRL    97
#define KC_KPSLASH      98
#define KC_SYSRQ        99
#define KC_RIGHTALT     100
#define KC_HOME         102
#define KC_UP           103
#define KC_PAGEUP       104
#define KC_LEFT         105
#define KC_RIGHT        106
#define KC_END          107
#define KC_DOWN         108
#define KC_PAGEDOWN     109
#define KC_INSERT       110
#define KC_DELETE       111
#define KC_PAUSE        119
#define KC_LEFTMETA     125
#define KC_RIGHTMETA    126
#define KC_COMPOSE      127
#define KC_MAX          255

// ioctl requests of /dev/input/*
#define INPUTIO_GET_INFO    0x4900  // arg: input_info_t *
#define INPUTIO_NONBLOCK    0x4901  // arg: 1 reads don't wait (EAGAIN), 0 they wait
#define INPUTIO_GRAB        0x4902  // arg: 1 only this open gets the events (EBUSY if
                                    // another one has them), 0 lets go
#define INPUTIO_PENDING     0x4903  // returns the number of events waiting
#define INPUTIO_FLUSH       0x4904  // throws away the events waiting
#define INPUTIO_REVOKE      0x4905  // this open gets no more events (for good)

#define INPUT_TYPE_KEYBOARD 1
#define INPUT_TYPE_MOUSE    2

// Modifier keys held (input_info_t.mods)
#define INPUT_MOD_SHIFT     1
#define INPUT_MOD_CTRL      2
#define INPUT_MOD_ALT       4
#define INPUT_MOD_META      8

typedef struct input_info {
    char name[32];          // "PS/2 keyboard", "mouse"
    uint32_t type;          // INPUT_TYPE_*
    uint32_t has_wheel;     // mouse: REL_WHEEL events come
    int32_t x, y;           // mouse: where the kernel's pointer is (screen pixels)
    uint32_t buttons;       // mouse: held buttons, bit 0 left, 1 right, 2 middle
    uint32_t mods;          // keyboard: INPUT_MOD_* held
    uint32_t grabbed;       // 1 if an open has grabbed the device
    uint32_t reserved[4];
} input_info_t;

#endif
