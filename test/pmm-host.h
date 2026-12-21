// Host harness for the real PMM. No guest instructions or real IRQs.
// Only the reference table needs backing memory. Frames are opaque addresses.
#include <mm/mm.h>
#include <boot_info.h>
#include <proc/spinlock.h>
#ifdef CACHE_SIM
#include <valgrind/cachegrind.h>
#endif

static unsigned char refmem[2 * 1024 * 1024];
#undef PHYS_TO_VIRT
#define PHYS_TO_VIRT(p) ((void *)refmem)
#include "mm.c"

extern int printf(const char *, ...);
extern void abort(void);
struct timestamp { long sec, ns; };
extern int clock_gettime(int, struct timestamp *);

static boot_info_t boot;
boot_info_t *get_boot_info(void) { return &boot; }
static unsigned host_cpu;
unsigned arch_memory_cpu(void) { return host_cpu; }
void spinlock_init(spinlock_t *l, const char *name) { *l = (spinlock_t)SPINLOCK_INIT(name); }
uint64_t spin_lock_irqsave(spinlock_t *l) {
    if(__atomic_exchange_n(&l->locked, 1, __ATOMIC_ACQUIRE))
        abort();
    return 0;
}
void spin_unlock_irqrestore(spinlock_t *l, uint64_t f) {
    (void)f;
    __atomic_store_n(&l->locked, 0, __ATOMIC_RELEASE);
}
