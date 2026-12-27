/*
 * Interrupt objects (kernel/include/shared/device.h): a vector of a device that
 * a driver in user space drives.
 *
 * The handler only counts and sets SIGNALED, which wakes the driver's thread;
 * nothing is masked, because MSI, all that the buses give today, is a message,
 * not a level that would come again at once. A bus with level interrupts would
 * mask here and unmask when the driver waits again. While SIGNALED is still set (the driver is busy) further ones
 * only count, so a driver under load is not interrupted for each.
 */

#include <proc/hwdev.h>
#include <proc/handle.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/spinlock.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/idt.h>
#include <mm/memory.h>
#include <arch/x86_64/timer.h>
#include <mm/kheap.h>
#include <shared/string.h>
#include <shared/errno.h>

typedef struct interrupt {
    kobject_t obj;
    hwdev_t *dev;              // referenced
    int index;                      // of the device's interrupts
    uint8_t vector;                 // 0: not attached any more (dev->lock)
    uint64_t count;                 // times it came (the slot's lock)
    struct interrupt *next;         // in dev->interrupts (dev->lock)
} interrupt_t;

// By vector. The handler of a vector stays installed when its interrupt goes:
// one still on its way then finds an empty slot
static struct {
    spinlock_t lock;
    interrupt_t *irq;
} slots[IRQ_MSI_LAST - IRQ_MSI_FIRST + 1] = {
    [0 ... IRQ_MSI_LAST - IRQ_MSI_FIRST] = { SPINLOCK_INIT("user irq"), NULL }
};

static void user_irq(struct regs *r) {
    int i = (int) r->int_no - IRQ_MSI_FIRST;
    uint64_t f = spin_lock_irqsave(&slots[i].lock);
    interrupt_t *irq = slots[i].irq;
    if(irq) {
        irq->count++;
        kobj_signal(&irq->obj, 0, H_SIGNAL_SIGNALED);
    }
    spin_unlock_irqrestore(&slots[i].lock, f);
}

static void set_slot(uint8_t vector, interrupt_t *irq) {
    int i = vector - IRQ_MSI_FIRST;
    uint64_t f = spin_lock_irqsave(&slots[i].lock);
    slots[i].irq = irq;
    spin_unlock_irqrestore(&slots[i].lock, f);
}

// The device stops sending it (dev->lock held)
static void detach(interrupt_t *irq) {
    if(irq->vector == 0)
        return;
    irq->dev->bus->irq_detach(irq->dev->node, irq->vector);
    set_slot(irq->vector, NULL);
    irq_set_name(irq->vector, NULL);
    irq_free_vector(irq->vector);
    irq->vector = 0;
    for(interrupt_t **pp = &irq->dev->interrupts; *pp; pp = &(*pp)->next)
        if(*pp == irq) {
            *pp = irq->next;
            break;
        }
}

void interrupts_close(hwdev_t *dev) {
    while(dev->interrupts) {
        interrupt_t *irq = dev->interrupts;
        detach(irq);
        kobj_signal(&irq->obj, 0, H_SIGNAL_PEER_CLOSED);
    }
}

static void interrupt_destroy(kobject_t *o) {
    kobj_put(&((interrupt_t *) o)->dev->obj);
    kfree(o);
}

static void interrupt_zero_handles(kobject_t *o) {
    interrupt_t *irq = (interrupt_t *) o;
    mutex_lock(&irq->dev->lock);
    detach(irq);
    mutex_unlock(&irq->dev->lock);
}

static void interrupt_describe(kobject_t *o, kobj_desc_t *d) {
    interrupt_t *irq = (interrupt_t *) o;
    int cpu = irq->vector ? irq_get_cpu(irq->vector) : -1;
    d->peer = irq->dev->obj.koid;
    snprintf(d->info, sizeof(d->info), "index=%d vector=0x%x cpu=%d count=%lu", irq->index, irq->vector, cpu,
             (unsigned long) irq->count);
}

static const kobject_ops_t interrupt_ops = {
    .name = "irq",
    .destroy = interrupt_destroy,
    .on_zero_handles = interrupt_zero_handles,
    .user_signals = H_SIGNAL_SIGNALED,
    .describe = interrupt_describe,
};

// Interrupt index of dev for a new object (dev->lock held): 0 or -errno
static int attach(interrupt_t *irq) {
    hwdev_t *dev = irq->dev;
    if(dev->closed)
        return -ENODEV;
    mx_device_info_t info = { .interrupts = 0 };
    dev->bus->info(dev->node, &info);
    if((uint32_t) irq->index >= info.interrupts)
        return -ENOENT;
    for(interrupt_t *i = dev->interrupts; i; i = i->next)
        if(i->index == irq->index)
            return -EBUSY;
    uint8_t vector = irq_alloc_vector();
    if(vector == 0)
        return -ENOSPC;
    irq->vector = vector;
    set_slot(vector, irq);
    install_ir(vector, IDT_GATE_KERNEL, GDT_KERNEL_CODE, &user_irq);
    irq_set_name(vector, "user driver");
    if(dev->bus->irq_attach(dev->node, irq->index, vector) < 0) {
        set_slot(vector, NULL);
        irq_set_name(vector, NULL);
        irq_free_vector(vector);
        irq->vector = 0;
        return -EIO;
    }
    irq->next = dev->interrupts;
    dev->interrupts = irq;
    return 0;
}

uint64_t sys_device_get_interrupt(uint64_t h, uint64_t index, uint64_t flags) {
    kobject_t *o;
    if(flags || index > 0x7FF)
        return (uint64_t) -EINVAL;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_DEVICE, H_RIGHT_WRITE, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    interrupt_t *irq = kmalloc(sizeof(*irq));
    if(irq == NULL) {
        kobj_put(o);
        return (uint64_t) -ENOMEM;
    }
    memset(irq, 0, sizeof(*irq));
    irq->dev = (hwdev_t *) o;      // the reference is the object's now
    irq->index = (int) index;
    kobj_init(&irq->obj, H_TYPE_INTERRUPT, &interrupt_ops, 0);
    // The handle first: closing it (or a failure below) detaches
    r = handle_create(get_cur_proc(), &irq->obj, H_RIGHTS_INTERRUPT);
    if(r > 0) {
        mutex_lock(&irq->dev->lock);
        int err = attach(irq);
        mutex_unlock(&irq->dev->lock);
        if(err < 0) {
            handle_close(get_cur_proc(), r);
            r = err;
        }
    }
    kobj_put(&irq->obj);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_interrupt_set_cpu(uint64_t h, uint64_t cpu) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), (int) h, H_TYPE_INTERRUPT, H_RIGHT_WRITE, &o, NULL);
    if(r < 0)
        return (uint64_t) (int64_t) r;
    interrupt_t *irq = (interrupt_t *) o;
    mutex_lock(&irq->dev->lock);
    if(irq->vector == 0)
        r = -ENODEV;
    else if(cpu >= (uint64_t) cpu_count() || irq_set_cpu(irq->vector, (int) cpu) < 0)
        r = -EINVAL;
    mutex_unlock(&irq->dev->lock);
    kobj_put(o);
    return (uint64_t) (int64_t) r;
}
