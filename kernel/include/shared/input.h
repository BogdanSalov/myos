#ifndef INPUT_H
#define INPUT_H

#include <types.h>

/*
 * Input devices (shared with the kernel: kernel/drivers/input/input.c). The types
 * and codes of the events have the values of Linux evdev.
 *
 * A device is a channel (libsys, include/libsys/calls.h): the device writes
 * messages to one end, whoever reads the other end gets its events. There
 * are no device files: mx_input_connect(MX_INPUT_KEYBOARD, 0, &h) gives a new
 * connection to a kernel device (every connection gets every event from the
 * moment it was made; the first message is INPUT_MSG_INFO). Normally only
 * seatd connects: it forwards the events of each device to the session
 * shown, on a channel of its own per session, and takes them away when the
 * user switches (it closes its end: the session sees PEER_CLOSED). Programs
 * get their input from seatd (lib/libseat/include/seat.h) or from the compositor.
 * A driver in a program (later) writes the same messages to a channel it
 * hands to seatd.
 *
 * Messages (input_msg_t, whole messages only):
 *   device -> reader  INPUT_MSG_EVENTS count, ev[count]: 1..64 events, whole
 *                     groups (a mouse packet, a key: they end with EV_SYN /
 *                     SYN_REPORT; only a group longer than 64 is split)
 *                     INPUT_MSG_INFO info: what the device is and its state
 *                     (the first message, and the answer to GET_INFO)
 *   reader -> device  INPUT_MSG_GET_INFO: send INFO (seatd does it when it
 *                     shows a session: the pointer's position comes with it)
 *                     INPUT_MSG_EVENTS: inject events as if they came from the
 *                     device, to every connection (kernel devices; tests)
 * Lost events (a reader too slow: 256 messages queued at most) show as an
 * EV_SYN / SYN_DROPPED event before the next ones that fit.
 *
 * The kernel gives only key codes: the characters come from a keymap in the
 * program (lib/keymap.h), and terminals (consoled, the compositor's term) turn
 * keys into bytes for their pty.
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
#define KC_102ND        86      // the key left of Z on ISO keyboards
#define KC_F11          87
#define KC_F12          88
#define KC_RO           89      // JIS keyboards (ABNT2: / ?)
#define KC_KATAKANAHIRAGANA 93
#define KC_HENKAN       92
#define KC_MUHENKAN     94
#define KC_KPJPCOMMA    95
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
#define KC_MUTE         113
#define KC_VOLUMEDOWN   114
#define KC_VOLUMEUP     115
#define KC_POWER        116
#define KC_KPEQUAL      117
#define KC_PAUSE        119
#define KC_KPCOMMA      121     // ABNT2 keypad '.'
#define KC_YEN          124
#define KC_LEFTMETA     125
#define KC_RIGHTMETA    126
#define KC_COMPOSE      127     // the Menu key
#define KC_STOP         128
#define KC_HELP         138
#define KC_CALC         140
#define KC_SETUP        141
#define KC_SLEEP        142
#define KC_WAKEUP       143
#define KC_PROG1        148     // programmable buttons of laptops
#define KC_PROG2        149
#define KC_MAIL         155
#define KC_BOOKMARKS    156
#define KC_COMPUTER     157
#define KC_BACK         158
#define KC_FORWARD      159
#define KC_NEXTSONG     163
#define KC_PLAYPAUSE    164
#define KC_PREVIOUSSONG 165
#define KC_STOPCD       166
#define KC_HOMEPAGE     172
#define KC_REFRESH      173
#define KC_F22          192     // laptops: the touchpad was switched on
#define KC_F23          193     // laptops: the touchpad was switched off
#define KC_SEARCH       217
#define KC_BRIGHTNESSDOWN 224
#define KC_BRIGHTNESSUP 225
#define KC_MEDIA        226
#define KC_SWITCHVIDEOMODE 227
#define KC_BATTERY      236
#define KC_BLUETOOTH    237
#define KC_WLAN         238
#define KC_MICMUTE      248
#define KC_MAX          255

// Kernel devices (mx_input_connect; MX_INPUT_KEYBOARD, MX_INPUT_MOUSE in libsys)
#define INPUT_DEV_KEYBOARD  0       // the PS/2 keyboard
#define INPUT_DEV_MOUSE     1       // every pointing device (PS/2 and USB mice, tablets)
#define INPUT_DEVS          2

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
    uint32_t readers;       // connections to the device now
    uint32_t reserved[4];
} input_info_t;

// Messages on an input channel
#define INPUT_MSG_EVENTS    1
#define INPUT_MSG_INFO      2
#define INPUT_MSG_GET_INFO  3
#define INPUT_MSG_MAX_EVENTS 64
#define INPUT_MSG_HDR       8       // type + count
#define INPUT_MSG_SIZE(n)   (INPUT_MSG_HDR + (uint32_t) (n) * (uint32_t) sizeof(input_event_t))
#define INPUT_INFO_SIZE     (INPUT_MSG_HDR + (uint32_t) sizeof(input_info_t))

typedef struct input_msg {
    uint32_t type;          // INPUT_MSG_*
    uint32_t count;         // EVENTS: how many in ev; else 0
    union {
        input_event_t ev[INPUT_MSG_MAX_EVENTS];
        input_info_t info;
    };
} input_msg_t;

#ifndef __MYOS_KERNEL__
#include <libsys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Reading and writing an input channel (lib/libinput/input.c). input_read: 1 a message
 * in *m (bad ones are skipped), 0 none now, -1 the device is gone (or the
 * handle is bad). input_inject: events to a device (a connection of
 * mx_input_connect), input_get_info: asks for INFO; both 0 or -1 (errno)
 */
int input_read(mx_handle_t h, input_msg_t *m);
int input_inject(mx_handle_t h, const input_event_t *ev, int n);
int input_get_info(mx_handle_t h);

#ifdef __cplusplus
}
#endif
#endif

#endif
