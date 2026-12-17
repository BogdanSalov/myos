/*
 * Generic wireless control dispatch.
 *
 * Hardware drivers register an ioctl callback; the network core knows only
 * this interface and the shared userspace ABI, not individual Wi-Fi devices.
 */
#include <net/wireless.h>
#include <net/netdev.h>
#include <proc/spinlock.h>
#include <shared/errno.h>

#define WIRELESS_IOCTL_HANDLERS 4U

static wireless_ioctl_fn handlers[WIRELESS_IOCTL_HANDLERS];
static unsigned handler_count;
static spinlock_t wireless_lock = SPINLOCK_INIT("wireless ioctl");

int wireless_register_ioctl(wireless_ioctl_fn handler) {
    if(handler == NULL)
        return -1;
    uint64_t flags = spin_lock_irqsave(&wireless_lock);
    for(unsigned i = 0; i < handler_count; i++) {
        if(handlers[i] == handler) {
            spin_unlock_irqrestore(&wireless_lock, flags);
            return 0;
        }
    }
    if(handler_count >= WIRELESS_IOCTL_HANDLERS) {
        spin_unlock_irqrestore(&wireless_lock, flags);
        return -1;
    }
    handlers[handler_count++] = handler;
    spin_unlock_irqrestore(&wireless_lock, flags);
    return 0;
}

int wireless_ioctl(uint64_t request, void *user_argument) {
    wireless_ioctl_fn local[WIRELESS_IOCTL_HANDLERS];
    uint64_t flags = spin_lock_irqsave(&wireless_lock);
    unsigned count = handler_count;
    for(unsigned i = 0; i < count; i++)
        local[i] = handlers[i];
    spin_unlock_irqrestore(&wireless_lock, flags);

    for(unsigned i = 0; i < count; i++) {
        int result = local[i](request, user_argument);
        if(result != -ENOIOCTLCMD)
            return result;
    }
    return -ENOIOCTLCMD;
}
