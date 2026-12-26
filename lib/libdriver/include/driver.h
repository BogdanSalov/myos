#ifndef DRIVER_H
#define DRIVER_H

#include <driver_ring.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * libdriver: a driver in user space. A driver is a small static program in
 * /system/drivers/<name>/ with a manifest <name>.drv (system/services/devmgr);
 * devmgr starts one process per device, without any privilege, with the device
 * as its startup handle 1. The example is system/drivers/edu.
 *
 *   static const drv_ops_t ops = { .request_size = ..., .start = ..., ... };
 *   int main(void) { return drv_main(&ops, &state); }
 *
 * drv_main is the only thread and its loop: interrupts, then requests, then all
 * replies at once, then one system call that wakes a client and sleeps for the
 * next interrupt or request. Nothing in it is allocated per request.
 * The callbacks never block: a request the device has no room for is refused
 * (request returns 0) and offered again after the next interrupt.
 *
 * Memory: use drv_log and not stdio, no malloc, no big static buffers. What a
 * client needs (rings, data) is the client's memory.
 */

typedef struct drv drv_t;
typedef struct drv_client drv_client_t;

typedef struct drv_ops {
    uint32_t request_size, reply_size;  // ring entries: the protocol of the driver's class
    uint64_t dma_max_addr;              // the highest address the device can use; 0: no DMA
    int map_buffers;                    // clients' buffers are mapped too (drv_buffer_t.map)
    mx_status_t (*start)(drv_t *d);     // sets the device up; an error ends the driver
    void (*interrupt)(drv_t *d, uint32_t index);
    // A copy of the request. 1: taken, exactly one drv_reply will follow, now or
    // later; 0: no room now. An invalid one is taken and answered with an error
    int (*request)(drv_t *d, drv_client_t *c, const void *request);
    void (*timer)(drv_t *d);            // drv_set_timer, or NULL
    int (*poll)(drv_t *d);              // while spinning (drv_set_spin): 1 when it did something; or NULL
    void (*stop)(drv_t *d);             // before the end, or NULL. The kernel stops DMA and interrupts
} drv_ops_t;

// Runs the driver; the exit code of main
int drv_main(const drv_ops_t *ops, void *state);

void *drv_state(drv_t *d);
mx_handle_t drv_device(drv_t *d);       // for libsys/device.h
const mx_device_info_t *drv_info(drv_t *d);

// Registers of the device; NULL on error
volatile void *drv_map_registers(drv_t *d, uint32_t resource, uint32_t options);    // MX_MMIO_WC
// Interrupts 0..count-1 will come to ops->interrupt, from PCI devices after
// mx_device_set_dma(drv_device(d), 1), which allows their DMA too. drv_info()->interrupts 0: poll with drv_set_timer
mx_status_t drv_enable_interrupts(drv_t *d, uint32_t count);

// Memory for rings of the device: contiguous, zeroed, never freed before the end
typedef struct drv_dma {
    void *ptr;
    uint64_t addr;                      // for the device
} drv_dma_t;
mx_status_t drv_dma_alloc(drv_t *d, uint64_t size, drv_dma_t *out);

// Answers one taken request. The client sees it when the callback returns
void drv_reply(drv_client_t *c, const void *reply);

// A client's buffer: [offset, offset + len) must be inside it, attached for
// access (DRV_BUFFER_*). addr: where the device finds it, and how many of the len
// bytes are in one piece there. 0: a wrong request
uint64_t drv_buffer_addr(drv_client_t *c, uint64_t id, uint64_t offset, uint64_t len, uint32_t access,
                         uint64_t *addr);
void *drv_buffer_ptr(drv_client_t *c, uint64_t id, uint64_t offset, uint64_t len, uint32_t access);

// ops->timer once, after that (0: not any more)
void drv_set_timer(drv_t *d, mx_duration_t after);
// Looks for requests this long before each sleep instead of being woken: less
// delay for a CPU. For devices under steady load on machines with CPUs to spare
void drv_set_spin(drv_t *d, mx_duration_t spin);

// A line on the console: %s %d %u %x %lx %lu
void drv_log(drv_t *d, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Registers. The device sees memory writes made before a register write, and
// what a register read reports is in memory: order of the CPU (x86) and the
// compiler (the barriers)
#define drv_barrier() __asm__ __volatile__("" ::: "memory")
static inline uint32_t drv_read32(volatile void *regs, uint32_t off) {
    uint32_t v = *(volatile uint32_t *) ((volatile uint8_t *) regs + off);
    drv_barrier();
    return v;
}
static inline void drv_write32(volatile void *regs, uint32_t off, uint32_t v) {
    drv_barrier();
    *(volatile uint32_t *) ((volatile uint8_t *) regs + off) = v;
}
static inline uint64_t drv_read64(volatile void *regs, uint32_t off) {
    uint64_t v = *(volatile uint64_t *) ((volatile uint8_t *) regs + off);
    drv_barrier();
    return v;
}
static inline void drv_write64(volatile void *regs, uint32_t off, uint64_t v) {
    drv_barrier();
    *(volatile uint64_t *) ((volatile uint8_t *) regs + off) = v;
}

#ifdef __cplusplus
}
#endif

#endif
