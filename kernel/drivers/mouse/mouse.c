/*
 * The kernel's pointer, the reports of every pointing device (mouse_report) and
 * the PS/2 mouse (its bytes come from kernel/drivers/input/i8042.c)
 */

#include <arch/x86_64/clock.h>
#include <drivers/i8042.h>
#include <drivers/input.h>
#include <drivers/mouse.h>
#include <drivers/video.h>
#include <kmsg.h>
#include <proc/spinlock.h>
#include <shared/input.h>

static pointer_state_t pointer;
static unsigned button_counts[MOUSE_BUTTONS];
static int wheels;                  // mice with a wheel
// One report at a time: the PS/2 interrupt and the "usb-io" thread both report,
// and a group of events must not be split by another device's
static spinlock_t report_lock = SPINLOCK_INIT("mouse");

pointer_state_t mouse_pointer() {
    uint64_t f = spin_lock_irqsave(&report_lock);
    pointer_state_t now = pointer;
    spin_unlock_irqrestore(&report_lock, f);
    return now;
}

int mouse_has_wheel() {
    return __atomic_load_n(&wheels, __ATOMIC_RELAXED) > 0;
}

void mouse_wheel_count(int delta) {
    __atomic_add_fetch(&wheels, delta, __ATOMIC_SEQ_CST);
}

// A coordinate moved by delta, kept inside 0 .. size - 1
static int move_within(int at, int delta, int size) {
    int64_t to = (int64_t) at + delta;
    if(to >= size)
        to = size - 1;
    return to < 0 ? 0 : (int) to;
}

/**
 * A report of one pointing device: moves the kernel's pointer and gives the
 * events to the mouse input device (motion, wheels, the buttons that changed, then
 * SYN_REPORT). Every device has its own *held, so two mice don't see each
 * other's buttons as released
 */
static void mouse_report_locked(uint32_t *held, int dx, int dy, int wheel, int hwheel, uint32_t buttons) {
    static const uint16_t codes[MOUSE_BUTTONS] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA };
    buttons &= (1u << MOUSE_BUTTONS) - 1;
    pointer.x = move_within(pointer.x, dx, video_width());
    pointer.y = move_within(pointer.y, dy, video_height());
    uint32_t changed = buttons ^ *held;
    uint32_t old = pointer.buttons;
    for(int i = 0; i < MOUSE_BUTTONS; i++) {
        if(changed & (1u << i)) {
            if(buttons & (1u << i)) button_counts[i]++;
            else if(button_counts[i]) button_counts[i]--;
        }
    }
    *held = buttons;
    pointer.buttons = 0;
    for(int i = 0; i < MOUSE_BUTTONS; i++)
        if(button_counts[i]) pointer.buttons |= 1u << i;
    if(dx) input_report(INPUT_DEV_MOUSE, EV_REL, REL_X, dx, 0);
    if(dy) input_report(INPUT_DEV_MOUSE, EV_REL, REL_Y, dy, 0);
    if(hwheel) input_report(INPUT_DEV_MOUSE, EV_REL, REL_HWHEEL, hwheel, 0);
    if(wheel) input_report(INPUT_DEV_MOUSE, EV_REL, REL_WHEEL, wheel, 0);
    changed = old ^ pointer.buttons;
    for(int i = 0; i < MOUSE_BUTTONS; i++)
        if(changed & (1u << i))
            input_report(INPUT_DEV_MOUSE, EV_KEY, codes[i], (pointer.buttons >> i) & 1, 0);
    if(dx || dy || wheel || hwheel || changed) input_sync(INPUT_DEV_MOUSE);
}

void mouse_report(uint32_t *held, int dx, int dy, int wheel, int hwheel, uint32_t buttons) {
    uint64_t f = spin_lock_irqsave(&report_lock);
    mouse_report_locked(held, dx, dy, wheel, hwheel, buttons);
    spin_unlock_irqrestore(&report_lock, f);
}

/**
 * An absolute position (tablets, touch screens): x in 0..xmax, y in 0..ymax
 * is a point of the screen. Programs get relative motion (REL_X/REL_Y) that
 * takes the kernel's pointer there: they start at its position (INPUT_MSG_INFO)
 * and clamp to the screen like it, so they follow the device exactly
 */
void mouse_report_abs(uint32_t *held, uint32_t x, uint32_t xmax, uint32_t y, uint32_t ymax, int wheel, int hwheel,
                      uint32_t buttons) {
    int w = video_width(), h = video_height();
    if(xmax == 0)
        xmax = 1;
    if(ymax == 0)
        ymax = 1;
    if(x > xmax)
        x = xmax;
    if(y > ymax)
        y = ymax;
    int tx = (int) ((uint64_t) x * (w > 1 ? w - 1 : 0) / xmax);
    int ty = (int) ((uint64_t) y * (h > 1 ? h - 1 : 0) / ymax);
    uint64_t f = spin_lock_irqsave(&report_lock);
    mouse_report_locked(held, tx - pointer.x, ty - pointer.y, wheel, hwheel, buttons);
    spin_unlock_irqrestore(&report_lock, f);
}

/* ------------------------------------------------------------------------- */
/* PS/2 mouse                                                                */
/* ------------------------------------------------------------------------- */

#define PS2_DEFAULTS    0xF6
#define PS2_ENABLE      0xF4
#define PS2_SET_RATE    0xF3
#define PS2_GET_ID      0xF2
#define PS2_ID_WHEEL    3

// First byte of a packet
#define PACKET_BUTTONS  0x07        // left, right, middle: as in mouse_report
#define PACKET_FIRST    0x08        // always set
#define PACKET_X_SIGN   0x10
#define PACKET_Y_SIGN   0x20
#define PACKET_OVERFLOW 0xC0

#define PACKET_GAP_MS   500         // the bytes of one packet come within a few ms

static uint8_t packet[4];
static int packet_len = 3;          // 4 with a wheel (IntelliMouse)
static int packet_have;
static uint32_t ps2_held;

static int set_rate(uint8_t per_second) {
    return i8042_send(I8042_MOUSE, PS2_SET_RATE) < 0 ? -1 : i8042_send(I8042_MOUSE, per_second);
}

int mouse_setup() {
    if(i8042_send(I8042_MOUSE, PS2_DEFAULTS) < 0)
        return -1;
    // The rates 200, 100, 80 in a row turn the wheel on: the id changes, and packets
    // get a 4th byte
    set_rate(200);
    set_rate(100);
    set_rate(80);
    if(i8042_send(I8042_MOUSE, PS2_GET_ID) == 0 && i8042_reply(I8042_MOUSE) == PS2_ID_WHEEL) {
        packet_len = 4;
        mouse_wheel_count(1);
    }
    set_rate(100);
    if(i8042_send(I8042_MOUSE, PS2_ENABLE) < 0)
        return -1;
    printk(KERN_INFO "Mouse: PS/2%s\n", packet_len == 4 ? " with a wheel" : "");
    return 0;
}

static void packet_done() {
    uint8_t first = packet[0];
    if(first & PACKET_OVERFLOW)
        return;     // the motion is not valid
    // The motion has 9 bits, the sign is in the first byte; y grows upwards
    int dx = packet[1] - ((first & PACKET_X_SIGN) ? 256 : 0);
    int dy = packet[2] - ((first & PACKET_Y_SIGN) ? 256 : 0);
    // 4 bits with a sign, > 0: towards the user
    int wheel = packet_len == 4 ? ((packet[3] & 0x0F) ^ 8) - 8 : 0;
    mouse_report(&ps2_held, dx, -dy, -wheel, 0, first & PACKET_BUTTONS);
}

/**
 * A byte of the packets (with the lock of the controller held). After a lost byte the
 * packets are found again by the bit every first byte has, or by a pause
 */
void mouse_receive(uint8_t byte) {
    static uint32_t last_ms;
    uint32_t now = get_total_ticks();
    if(now - last_ms > PACKET_GAP_MS)
        packet_have = 0;
    last_ms = now;
    if(packet_have == 0 && !(byte & PACKET_FIRST))
        return;
    packet[packet_have++] = byte;
    if(packet_have == packet_len) {
        packet_have = 0;
        packet_done();
    }
}
