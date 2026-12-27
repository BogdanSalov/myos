/*
 * The PS/2 controller (kernel/include/drivers/i8042.h)
 */

#include <drivers/i8042.h>
#include <drivers/io.h>
#include <drivers/keyboard.h>
#include <drivers/mouse.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/timer.h>
#include <proc/mutex.h>
#include <proc/spinlock.h>
#include <kmsg.h>

#define PORT_DATA       0x60
#define PORT_STATUS     0x64        // read
#define PORT_COMMAND    0x64        // write

#define STATUS_OUTPUT   0x01        // a byte waits in PORT_DATA
#define STATUS_INPUT    0x02        // the controller has not taken the last byte written
#define STATUS_MOUSE    0x20        // the waiting byte comes from the mouse

#define CMD_READ_CONFIG     0x20
#define CMD_WRITE_CONFIG    0x60
#define CMD_MOUSE_OFF       0xA7
#define CMD_MOUSE_ON        0xA8
#define CMD_KEYBOARD_OFF    0xAD
#define CMD_KEYBOARD_ON     0xAE
#define CMD_TO_MOUSE        0xD4    // the next data byte goes to the mouse

#define CONFIG_KEYBOARD_IRQ     0x01
#define CONFIG_MOUSE_IRQ        0x02
#define CONFIG_KEYBOARD_STOPPED 0x10
#define CONFIG_MOUSE_STOPPED    0x20
#define CONFIG_TRANSLATE        0x40    // scan codes in set 1, which keyboard.c decodes
#define CONFIG_DEFAULT          0x47    // both interrupts, translation, "self test passed"

#define REPLY_ACK       0xFA
#define REPLY_RESEND    0xFE

#define WAIT_MS         50          // the controller
#define REPLY_MS        200         // a device
#define DRAIN_MAX       64          // bytes read at once: a broken controller never runs dry

#define IRQ_KEYBOARD    (IRQ_VECTOR_BASE + 1)
#define IRQ_MOUSE       (IRQ_VECTOR_BASE + 12)

// The two interrupts may arrive on different CPUs: status and data are read together
static spinlock_t lock = SPINLOCK_INIT("i8042");

/**
 * Waits until the bits of mask have the value want. 1, or 0 after ms
 */
static int wait_status(uint8_t mask, uint8_t want, uint32_t ms) {
    uint64_t end = clock_ns() + ms * NSEC_PER_MSEC;
    do {
        if((inportb(PORT_STATUS) & mask) == want)
            return 1;
        udelay(5);
    } while(clock_ns() < end);
    return 0;
}

static void write_byte(uint16_t port, uint8_t byte) {
    wait_status(STATUS_INPUT, 0, WAIT_MS);
    outportb(port, byte);
}

static void discard_output() {
    for(int i = 0; i < DRAIN_MAX && (inportb(PORT_STATUS) & STATUS_OUTPUT); i++)
        inportb(PORT_DATA);
}

static uint8_t read_config() {
    discard_output();       // a key pressed in the firmware must not pass for the answer
    write_byte(PORT_COMMAND, CMD_READ_CONFIG);
    return wait_status(STATUS_OUTPUT, STATUS_OUTPUT, REPLY_MS) ? inportb(PORT_DATA) : CONFIG_DEFAULT;
}

static void change_config(uint8_t clear, uint8_t set) {
    uint8_t config = (read_config() & ~clear) | set;
    write_byte(PORT_COMMAND, CMD_WRITE_CONFIG);
    write_byte(PORT_DATA, config);
}

int i8042_reply(i8042_port_t port) {
    uint8_t from = port == I8042_MOUSE ? STATUS_MOUSE : 0;
    for(int i = 0; i < DRAIN_MAX && wait_status(STATUS_OUTPUT, STATUS_OUTPUT, REPLY_MS); i++) {
        uint8_t source = inportb(PORT_STATUS) & STATUS_MOUSE;
        uint8_t byte = inportb(PORT_DATA);
        if(source == from)
            return byte;
    }
    return -1;
}

int i8042_send(i8042_port_t port, uint8_t byte) {
    for(int tries = 0; tries < 3; tries++) {
        if(port == I8042_MOUSE)
            write_byte(PORT_COMMAND, CMD_TO_MOUSE);
        write_byte(PORT_DATA, byte);
        // A key or a movement may still be on its way before the answer
        int reply;
        do {
            reply = i8042_reply(port);
        } while(reply >= 0 && reply != REPLY_ACK && reply != REPLY_RESEND);
        if(reply != REPLY_RESEND)
            return reply == REPLY_ACK ? 0 : -1;
    }
    return -1;
}

static void drain() {
    uint64_t flags = spin_lock_irqsave(&lock);
    for(int i = 0; i < DRAIN_MAX; i++) {
        uint8_t status = inportb(PORT_STATUS);
        if(!(status & STATUS_OUTPUT))
            break;
        uint8_t byte = inportb(PORT_DATA);
        if(status & STATUS_MOUSE)
            mouse_receive(byte);
        else
            keyboard_receive(byte);
    }
    spin_unlock_irqrestore(&lock, flags);
}

static void i8042_irq(struct regs *r) {
    (void) r;
    drain();
}

static void listen(uint32_t vector, const char *name) {
    install_ir(vector, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &i8042_irq);
    irq_set_name(vector, name);
}

void i8042_init() {
    // No device answers at these ports: the bus reads as ones
    if(inportb(PORT_STATUS) == 0xFF) {
        printk(KERN_INFO "PS/2: no controller\n");
        return;
    }
    uint64_t flags = irq_save();
    // Both ports quiet, so that nothing gets between a command and its answer
    write_byte(PORT_COMMAND, CMD_KEYBOARD_OFF);
    write_byte(PORT_COMMAND, CMD_MOUSE_OFF);
    change_config(CONFIG_KEYBOARD_STOPPED | CONFIG_MOUSE_IRQ, CONFIG_KEYBOARD_IRQ | CONFIG_TRANSLATE);
    write_byte(PORT_COMMAND, CMD_KEYBOARD_ON);
    keyboard_setup();

    write_byte(PORT_COMMAND, CMD_MOUSE_ON);
    change_config(CONFIG_MOUSE_STOPPED, 0);
    int mouse = mouse_setup() == 0;
    if(mouse)
        change_config(CONFIG_MOUSE_STOPPED, CONFIG_MOUSE_IRQ);
    else
        write_byte(PORT_COMMAND, CMD_MOUSE_OFF);
    discard_output();

    listen(IRQ_KEYBOARD, "keyboard");
    if(mouse)
        listen(IRQ_MOUSE, "mouse");
    // A byte that came while the lines were still masked gave no interrupt, and
    // the controller gives none for the next ones until it is read
    drain();
    irq_restore(flags);
}
