#ifndef RANDOM_H
#define RANDOM_H

/*
 * The kernel's random numbers (kernel/drivers/random/random.c): an entropy pool
 * and a ChaCha20 CRNG seeded from it. get_random_* never wait; before the pool
 * has 256 credited bits (random_ready() == 0) their output is only as good as
 * the boot data mixed so far. Users that need secrets wait with
 * random_wait_ready (getrandom() without GRND_NONBLOCK does)
 */

#include <types.h>

// After clock_init: boot data, RDSEED/RDRAND, CPU jitter (until ready)
void random_init(void);
// /dev/random and /dev/urandom (devfs_init)
void random_register(void);

// Data that differs between machines or boots (MAC addresses...): mixed, no credit
void add_device_randomness(const void *buf, size_t len);
// Every interrupt (isr_dispatch, interrupts off): its time on this CPU
void add_interrupt_randomness(uint64_t vector, uint64_t ip);
// Input events (keys, mouse): their time and value
void add_input_randomness(unsigned type, unsigned code, int value);

void get_random_bytes(void *buf, size_t len);
uint32_t get_random_u32(void);
uint64_t get_random_u64(void);
// 1 once the CRNG was seeded with 256 credited bits
int random_ready(void);
// Waits until random_ready (it collects CPU jitter meanwhile): 0, or -EINTR
int random_wait_ready(void);

// MX_INFO_RANDOM
struct info_buf;
void random_info(struct info_buf *b);

// getrandom(buf, len, flags) and the MyOS calls cprng_draw(buf, len),
// cprng_add_entropy(buf, len)
uint64_t sys_getrandom(uint64_t buf, uint64_t len, uint64_t flags);
uint64_t sys_cprng_draw(uint64_t buf, uint64_t len);
uint64_t sys_cprng_add_entropy(uint64_t buf, uint64_t len);

#endif
