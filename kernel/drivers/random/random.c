/*
 * Kernel random numbers (include/drivers/random.h), shaped like Linux's
 * drivers/char/random.c since 5.18:
 *
 * input pool   a BLAKE2s state every source is hashed into, with a count of the
 *              entropy bits credited to it (counted up to 256)
 * extraction   seed = the pool's hash; the pool goes on keyed with a hash of
 *              (seed, RDSEED words), so nothing that leaves reveals the pool
 * crng         a 32-byte ChaCha20 key. Each request takes one block of it: half
 *              is the next key (fast key erasure: an old output can't be
 *              computed from a later state), half the key of the request's own
 *              ChaCha20 stream. Reseeded from the pool at 128 and 256 credited
 *              bits, then every 5..60 s while it is in use
 *
 * Sources: RDSEED/RDRAND at boot and at every extraction (credited at boot:
 * the CPU is trusted like Linux's default; random.trust_cpu=off), CPU jitter
 * (TSC deltas of memory work, with HPET reads) at boot and while someone waits,
 * the TSC and rip of every interrupt (per-CPU fast pool, 1 bit per 64),
 * input events, boot data, the RTC and MAC addresses (not credited).
 *
 * Ready = 256 credited bits: getrandom() waits for it (GRND_NONBLOCK: EAGAIN),
 * /dev/random too; /dev/urandom, GRND_INSECURE and the kernel never wait.
 */

#include <drivers/random.h>
#include <crypto/blake2s.h>
#include <crypto/chacha.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/hpet.h>
#include <arch/x86_64/percpu.h>
#include <drivers/rtc.h>
#include <fs/devfs.h>
#include <mm/uaccess.h>
#include <proc/mutex.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <boot_info.h>
#include <shared/errno.h>
#include <shared/poll.h>
#include <shared/string.h>
#include <kmsg.h>

#define POOL_READY_BITS     256
#define POOL_EARLY_BITS     128
#define RESEED_MAX_NS       (60ULL * 1000000000ULL)
#define RESEED_MIN_NS       (5ULL * 1000000000ULL)
#define FAST_POOL_IRQS      64          // interrupts per credited bit
#define JITTER_PER_BIT      8           // samples that pass the stuck test per bit
#define JITTER_BOOT_MAX     (1 << 17)   // samples at boot at most

static struct {
    spinlock_t lock;
    blake2s_state_t hash;
} pool = { .lock = SPINLOCK_INIT("random pool") };

static struct {
    spinlock_t lock;
    uint8_t key[CHACHA_KEY_SIZE];
    uint64_t reseeded_ns;
} crng = { .lock = SPINLOCK_INIT("crng") };

static volatile unsigned pool_bits;     // credited, up to POOL_READY_BITS
static volatile int crng_is_ready;
static volatile int inited;
static waitq_t ready_wq = WAITQ_INIT;
static sigsrc_t ready_src = SIGSRC_INIT("random source");  // /dev/random

// CPU random number instructions (CPUID 1 ECX 30, 7 EBX 18)
static int has_rdrand, has_rdseed, trust_cpu = 1;

// /proc/random
static struct {
    uint64_t reseeds, extracts;
    uint64_t cpu_words;             // RDSEED/RDRAND words mixed
    uint64_t jitter_samples, jitter_bits;
    uint64_t irq_dumps, input_events;
    uint64_t device_bytes, user_bytes;
    uint64_t ready_ns;
    const char *ready_by;
} st;

/* ------------------------------------------------------------------------- */
/* CPU instructions                                                          */
/* ------------------------------------------------------------------------- */

static int rdrand64(uint64_t *v) {
    for(int i = 0; i < 10; i++) {
        uint8_t ok;
        asm volatile("rdrand %0; setc %1" : "=r" (*v), "=qm" (ok) : : "cc");
        if(ok)
            return 1;
    }
    return 0;
}

static int rdseed64(uint64_t *v) {
    // RDSEED may run dry for a while: a few tries, then RDRAND
    for(int i = 0; i < 4; i++) {
        uint8_t ok;
        asm volatile("rdseed %0; setc %1" : "=r" (*v), "=qm" (ok) : : "cc");
        if(ok)
            return 1;
        asm volatile("pause");
    }
    return 0;
}

// A word for a seed: RDSEED, else RDRAND, else 0
static int arch_seed_word(uint64_t *v) {
    if(has_rdseed && rdseed64(v))
        return 1;
    if(has_rdrand && rdrand64(v))
        return 1;
    *v = 0;
    return 0;
}

static inline uint64_t rol64(uint64_t x, int n) {
    return (x << n) | (x >> (64 - n));
}

// SipHash's round: the per-CPU interrupt pool and the jitter collector
// (Linux fast_mix): cheap enough for every interrupt
#define SIPROUND(a, b, c, d) do { \
        a += b; b = rol64(b, 13); b ^= a; a = rol64(a, 32); \
        c += d; d = rol64(d, 16); d ^= c; \
        a += d; d = rol64(d, 21); d ^= a; \
        c += b; b = rol64(b, 17); b ^= c; c = rol64(c, 32); \
    } while(0)

static void fast_mix(uint64_t s[4], uint64_t v1, uint64_t v2) {
    s[3] ^= v1;
    SIPROUND(s[0], s[1], s[2], s[3]);
    s[0] ^= v1;
    s[3] ^= v2;
    SIPROUND(s[0], s[1], s[2], s[3]);
    s[0] ^= v2;
}

/* ------------------------------------------------------------------------- */
/* The pool and the CRNG                                                     */
/* ------------------------------------------------------------------------- */

static void mix_pool_bytes(const void *buf, size_t len) {
    uint64_t f = spin_lock_irqsave(&pool.lock);
    blake2s_update(&pool.hash, buf, len);
    spin_unlock_irqrestore(&pool.lock, f);
}

/*
 * out = len bytes of the pool (Linux extract_entropy): seed = the pool's hash,
 * next key of the pool = BLAKE2s(seed, block), output = BLAKE2s(seed, block')
 * where the block has fresh RDSEED words and a counter
 */
static void extract_entropy(uint8_t *out, size_t len) {
    struct {
        uint64_t words[(BLAKE2S_BLOCK_SIZE - sizeof(uint64_t)) / sizeof(uint64_t)];
        uint64_t counter;
    } block;
    uint8_t seed[BLAKE2S_HASH_SIZE], next_key[BLAKE2S_HASH_SIZE];
    for(size_t i = 0; i < sizeof(block.words) / sizeof(block.words[0]); i++)
        if(!arch_seed_word(&block.words[i]))
            block.words[i] = rdtsc();
    block.counter = 0;
    uint64_t f = spin_lock_irqsave(&pool.lock);
    blake2s_final(&pool.hash, seed);
    blake2s(next_key, &block, seed, sizeof(next_key), sizeof(block), sizeof(seed));
    blake2s_init_key(&pool.hash, BLAKE2S_HASH_SIZE, next_key, sizeof(next_key));
    spin_unlock_irqrestore(&pool.lock, f);
    while(len) {
        size_t n = len < BLAKE2S_HASH_SIZE ? len : BLAKE2S_HASH_SIZE;
        block.counter++;
        blake2s(out, &block, seed, n, sizeof(block), sizeof(seed));
        out += n;
        len -= n;
    }
    __atomic_add_fetch(&st.extracts, 1, __ATOMIC_RELAXED);
    memzero_explicit(seed, sizeof(seed));
    memzero_explicit(next_key, sizeof(next_key));
    memzero_explicit(&block, sizeof(block));
}

static void crng_reseed(void) {
    uint8_t key[CHACHA_KEY_SIZE];
    extract_entropy(key, sizeof(key));
    uint64_t f = spin_lock_irqsave(&crng.lock);
    memcpy(crng.key, key, sizeof(key));
    crng.reseeded_ns = clock_ns();
    spin_unlock_irqrestore(&crng.lock, f);
    __atomic_add_fetch(&st.reseeds, 1, __ATOMIC_RELAXED);
    memzero_explicit(key, sizeof(key));
}

/*
 * Before the first reseed the CRNG key is also a hash of the boot data (Linux
 * crng_pre_init_inject): early output differs between machines and boots
 */
static void crng_pre_init_inject(const void *buf, size_t len) {
    blake2s_state_t h;
    uint64_t f = spin_lock_irqsave(&crng.lock);
    blake2s_init(&h, CHACHA_KEY_SIZE);
    blake2s_update(&h, crng.key, sizeof(crng.key));
    blake2s_update(&h, buf, len);
    blake2s_final(&h, crng.key);
    spin_unlock_irqrestore(&crng.lock, f);
}

static void credit_init_bits(unsigned bits, const char *source) {
    if(bits == 0 || crng_is_ready)
        return;
    unsigned orig, nb;
    do {
        orig = __atomic_load_n(&pool_bits, __ATOMIC_ACQUIRE);
        nb = orig + bits > POOL_READY_BITS ? POOL_READY_BITS : orig + bits;
    } while(!__atomic_compare_exchange_n(&pool_bits, &orig, nb, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    if(orig < POOL_READY_BITS && nb >= POOL_READY_BITS) {
        crng_reseed();
        st.ready_ns = clock_ns();
        st.ready_by = source;
        __atomic_store_n(&crng_is_ready, 1, __ATOMIC_RELEASE);
        waitq_wake(&ready_wq);
        sigsrc_notify(&ready_src, H_SIGNAL_READABLE);
        printk(KERN_INFO "random: crng ready (%s)\n", source);
    } else if(orig < POOL_EARLY_BITS && nb >= POOL_EARLY_BITS) {
        crng_reseed();
    }
}

int random_ready(void) {
    return __atomic_load_n(&crng_is_ready, __ATOMIC_ACQUIRE);
}

// Ready: a reseed every max(5 s, min(60 s, uptime / 2)) while in use
static void crng_maybe_reseed(void) {
    if(!random_ready())
        return;
    uint64_t now = clock_ns(), interval = now / 2;
    if(interval > RESEED_MAX_NS)
        interval = RESEED_MAX_NS;
    if(interval < RESEED_MIN_NS)
        interval = RESEED_MIN_NS;
    if(now - __atomic_load_n(&crng.reseeded_ns, __ATOMIC_RELAXED) >= interval)
        crng_reseed();
}

// The key of one request (fast key erasure on the CRNG key)
static void crng_make_key(uint8_t out[CHACHA_KEY_SIZE]) {
    uint8_t blk[CHACHA_BLOCK_SIZE];
    crng_maybe_reseed();
    uint64_t f = spin_lock_irqsave(&crng.lock);
    chacha20_block(crng.key, 0, 0, blk);
    memcpy(crng.key, blk, CHACHA_KEY_SIZE);
    spin_unlock_irqrestore(&crng.lock, f);
    memcpy(out, blk + CHACHA_KEY_SIZE, CHACHA_KEY_SIZE);
    memzero_explicit(blk, sizeof(blk));
}

void get_random_bytes(void *buf, size_t len) {
    uint8_t key[CHACHA_KEY_SIZE], blk[CHACHA_BLOCK_SIZE];
    uint8_t *out = (uint8_t *) buf;
    crng_make_key(key);
    for(uint64_t ctr = 0; len; ctr++) {
        size_t n = len < CHACHA_BLOCK_SIZE ? len : CHACHA_BLOCK_SIZE;
        chacha20_block(key, ctr, 0, blk);
        memcpy(out, blk, n);
        out += n;
        len -= n;
    }
    memzero_explicit(key, sizeof(key));
    memzero_explicit(blk, sizeof(blk));
}

uint32_t get_random_u32(void) {
    uint32_t v;
    get_random_bytes(&v, sizeof(v));
    return v;
}

uint64_t get_random_u64(void) {
    uint64_t v;
    get_random_bytes(&v, sizeof(v));
    return v;
}

/* ------------------------------------------------------------------------- */
/* Sources                                                                   */
/* ------------------------------------------------------------------------- */

void add_device_randomness(const void *buf, size_t len) {
    if(!inited)
        return;
    uint64_t t = rdtsc();
    mix_pool_bytes(&t, sizeof(t));
    mix_pool_bytes(buf, len);
    if(!random_ready())
        crng_pre_init_inject(buf, len);
    __atomic_add_fetch(&st.device_bytes, len, __ATOMIC_RELAXED);
}

static uint8_t jitter_mem[8192];

// One sample: the TSC around memory work whose addresses depend on the last one
static uint64_t jitter_sample(uint64_t *state) {
    uint64_t t0 = rdtsc(), x = *state;
    for(int i = 0; i < 32; i++) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
        volatile uint8_t *p = &jitter_mem[(x >> 33) & (sizeof(jitter_mem) - 1)];
        *p = (uint8_t) (*p + 1);
    }
    uint64_t t1 = rdtsc();
    *state = x ^ t1;
    return t1 - t0;
}

/*
 * CPU execution jitter: every sample is mixed; 1 bit is credited per
 * JITTER_PER_BIT samples whose time, its change and the change of that are
 * all nonzero (jitterentropy's stuck test). HPET reads (slow, another clock)
 * go in every 16 samples. Stops at want credited bits or max samples
 */
static unsigned jitter_collect(unsigned want, unsigned max) {
    uint64_t s[4] = { rdtsc(), 0x736f6d6570736575ULL, 0x646f72616e646f6dULL, 0x6c7967656e657261ULL };
    uint64_t x = rdtsc(), prev = 0;
    int64_t prev2 = 0;
    unsigned good = 0, credited = 0, n;
    int hpet = hpet_present();
    for(n = 0; n < max; n++) {
        uint64_t d = jitter_sample(&x);
        uint64_t h = (hpet && (n & 15) == 0) ? hpet_counter() : 0;
        fast_mix(s, d, h ^ n);
        int64_t d2 = (int64_t) (d - prev), d3 = d2 - prev2;
        if(d && d2 && d3)
            good++;
        prev = d;
        prev2 = d2;
        if((n & 63) == 63) {
            mix_pool_bytes(s, sizeof(s));
            unsigned bits = good / JITTER_PER_BIT;
            good %= JITTER_PER_BIT;
            credited += bits;
            __atomic_add_fetch(&st.jitter_bits, bits, __ATOMIC_RELAXED);
            credit_init_bits(bits, "CPU jitter");
            if(credited >= want || random_ready())
                break;
        }
    }
    mix_pool_bytes(s, sizeof(s));
    __atomic_add_fetch(&st.jitter_samples, n, __ATOMIC_RELAXED);
    memzero_explicit(s, sizeof(s));
    return credited;
}

/*
 * Interrupts: the TSC, rip and vector go into this CPU's fast pool; every
 * FAST_POOL_IRQS of them (and not more than once a second once ready) the
 * fast pool goes into the input pool with 1 bit of credit
 */
void add_interrupt_randomness(uint64_t vector, uint64_t ip) {
    if(!inited)
        return;
    cpu_t *c = this_cpu();
    uint64_t t = rdtsc();
    fast_mix(c->rnd_fast, t ^ rol64(ip, 32), vector ^ ((uint64_t) c->id << 32) ^ (ip >> 32));
    if(++c->rnd_count < FAST_POOL_IRQS)
        return;
    uint64_t now = clock_ns();
    if(random_ready() && now - c->rnd_last < 1000000000ULL)
        return;
    c->rnd_count = 0;
    c->rnd_last = now;
    mix_pool_bytes(c->rnd_fast, sizeof(c->rnd_fast));
    __atomic_add_fetch(&st.irq_dumps, 1, __ATOMIC_RELAXED);
    credit_init_bits(1, "interrupts");
}

void add_input_randomness(unsigned type, unsigned code, int value) {
    if(!inited)
        return;
    // Into the fast pool of this CPU (its interrupt credits it), interrupts off
    uint64_t f = irq_save();
    cpu_t *c = this_cpu();
    fast_mix(c->rnd_fast, rdtsc(), ((uint64_t) type << 48) ^ ((uint64_t) code << 32) ^ (uint32_t) value);
    irq_restore(f);
    __atomic_add_fetch(&st.input_events, 1, __ATOMIC_RELAXED);
}

void random_init(void) {
    blake2s_init(&pool.hash, BLAKE2S_HASH_SIZE);
    inited = 1;
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (0), "c" (0));
    uint32_t max_leaf = a;
    asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (1), "c" (0));
    has_rdrand = (c >> 30) & 1;
    if(max_leaf >= 7) {
        asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (7), "c" (0));
        has_rdseed = (b >> 18) & 1;
    }
    char arg[8];
    if(cmdline_get("random.trust_cpu", arg, sizeof(arg)) &&
       (strcmp(arg, "off") == 0 || strcmp(arg, "0") == 0 || strcmp(arg, "n") == 0))
        trust_cpu = 0;

    // Boot data: differs between machines (not secret, no credit)
    boot_info_t *bi = get_boot_info();
    add_device_randomness(bi, sizeof(*bi));
    rtc_time_t rt;
    rtc_read(&rt);
    add_device_randomness(&rt, sizeof(rt));
    uint64_t now[2] = { clock_realtime_ns(), rdtsc() };
    add_device_randomness(now, sizeof(now));

    // The CPU's generator: 256 bits, credited if trusted
    unsigned words = 0;
    for(int i = 0; i < POOL_READY_BITS / 64; i++) {
        uint64_t v;
        if(arch_seed_word(&v)) {
            mix_pool_bytes(&v, sizeof(v));
            words++;
        }
    }
    st.cpu_words = words;
    memzero_explicit(&now, sizeof(now));
    if(trust_cpu && words == POOL_READY_BITS / 64)
        credit_init_bits(POOL_READY_BITS, has_rdseed ? "RDSEED" : "RDRAND");

    // CPU jitter: some always, until ready without a trusted CPU generator
    jitter_collect(random_ready() ? 64 : POOL_READY_BITS, random_ready() ? 4096 : JITTER_BOOT_MAX);
    if(!random_ready())
        crng_reseed();      // not ready: the best key there is for now
    printk(KERN_INFO "random: %s%s%s, %u of %u bits credited at boot%s\n",
           has_rdseed ? "RDSEED " : "", has_rdrand ? "RDRAND" : "no RDRAND",
           trust_cpu ? "" : " (not trusted)", pool_bits, POOL_READY_BITS,
           random_ready() ? "" : ": not ready yet");
}

static int ready_check(void *arg) {
    (void) arg;
    return random_ready();
}

int random_wait_ready(void) {
    while(!random_ready()) {
        // Like Linux: make entropy while waiting (CPU jitter), then sleep a little
        jitter_collect(POOL_READY_BITS, 1 << 14);
        if(random_ready())
            break;
        waitq_reason("entropy");
        if(waitq_sleep_check(&ready_wq, 10 * 1000000ULL, ready_check, NULL) < 0)
            return -EINTR;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Programs: getrandom, cprng_draw, /dev/random, /dev/urandom                */
/* ------------------------------------------------------------------------- */

// len random bytes to user memory: the CRNG output goes through a kernel buffer
static int64_t random_to_user(void *ubuf, size_t len) {
    uint8_t key[CHACHA_KEY_SIZE], blk[CHACHA_BLOCK_SIZE * 4];
    uint8_t *out = (uint8_t *) ubuf;
    size_t done = 0;
    crng_make_key(key);
    uint64_t ctr = 0;
    while(done < len) {
        size_t n = len - done < sizeof(blk) ? len - done : sizeof(blk);
        for(size_t i = 0; i < n; i += CHACHA_BLOCK_SIZE)
            chacha20_block(key, ctr++, 0, blk + i);
        if(copy_to_user(out + done, blk, n) < 0) {
            done = done ? done : (size_t) -EFAULT;
            break;
        }
        done += n;
    }
    memzero_explicit(key, sizeof(key));
    memzero_explicit(blk, sizeof(blk));
    return (int64_t) done;
}

// User bytes into the pool (no credit, like Linux writes to /dev/urandom)
static int64_t mix_from_user(const void *ubuf, size_t len) {
    uint8_t blk[256];
    size_t done = 0;
    while(done < len) {
        size_t n = len - done < sizeof(blk) ? len - done : sizeof(blk);
        if(copy_from_user(blk, (const uint8_t *) ubuf + done, n) < 0)
            return done ? (int64_t) done : -EFAULT;
        mix_pool_bytes(blk, n);
        done += n;
    }
    memzero_explicit(blk, sizeof(blk));
    __atomic_add_fetch(&st.user_bytes, len, __ATOMIC_RELAXED);
    return (int64_t) len;
}

#define GRND_NONBLOCK   1
#define GRND_RANDOM     2
#define GRND_INSECURE   4

uint64_t sys_getrandom(uint64_t buf, uint64_t len, uint64_t flags) {
    if(flags & ~(uint64_t) (GRND_NONBLOCK | GRND_RANDOM | GRND_INSECURE))
        return (uint64_t) -EINVAL;
    if((flags & GRND_INSECURE) && (flags & GRND_RANDOM))
        return (uint64_t) -EINVAL;
    if(len > 0x1FFFFFF)
        len = 0x1FFFFFF;        // Linux: at most 32 MB - 1 at a time
    if(!(flags & GRND_INSECURE) && !random_ready()) {
        if(flags & GRND_NONBLOCK)
            return (uint64_t) -EAGAIN;
        if(random_wait_ready() < 0)
            return (uint64_t) -EINTR;
    }
    return (uint64_t) random_to_user((void *) buf, len);
}

// cprng_draw(buf, len): the whole buffer, waiting until the CRNG is ready
uint64_t sys_cprng_draw(uint64_t buf, uint64_t len) {
    if(len > 0x1FFFFFF)
        return (uint64_t) -EINVAL;
    if(random_wait_ready() < 0)
        return (uint64_t) -EINTR;
    int64_t r = random_to_user((void *) buf, len);
    return r < 0 ? (uint64_t) r : 0;
}

// cprng_add_entropy(buf, len): up to 256 bytes into the pool, no credit
uint64_t sys_cprng_add_entropy(uint64_t buf, uint64_t len) {
    if(len > 256)
        return (uint64_t) -EINVAL;
    int64_t r = mix_from_user((const void *) buf, len);
    return r < 0 ? (uint64_t) r : 0;
}

static int64_t urandom_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) f; (void) off;
    return random_to_user(buf, n > 0x1FFFFFF ? 0x1FFFFFF : n);
}

static int64_t random_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    if(!random_ready()) {
        if(f->mode & VFS_NONBLOCK)
            return -EAGAIN;
        if(random_wait_ready() < 0)
            return -EINTR;
    }
    return urandom_read(f, buf, off, n);
}

static int64_t random_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    (void) f; (void) off;
    return mix_from_user(buf, n);
}

static int random_poll(vfile_t *f) {
    (void) f;
    return POLLOUT | (random_ready() ? POLLIN : 0);
}

static sigsrc_t *random_source(vfile_t *f) {
    (void) f;
    return &ready_src;
}

static const file_ops_t random_ops = {
    .read = random_read, .write = random_write, .poll = random_poll, .source = random_source
};
static const file_ops_t urandom_ops = { .read = urandom_read, .write = random_write };

void random_register(void) {
    devfs_register("random", &random_ops, 0, NULL);
    devfs_register("urandom", &urandom_ops, 0, NULL);
}

void random_text(textbuf_t *t) {
    uint64_t now = clock_ns();
    tb_printf(t, "Ready:          %s", random_ready() ? "yes" : "no");
    if(random_ready())
        tb_printf(t, " (%s, %lu ms after boot)", st.ready_by, (unsigned long) (st.ready_ns / 1000000));
    tb_printf(t, "\nPool bits:      %u of %u credited\n", pool_bits, POOL_READY_BITS);
    tb_printf(t, "CPU generator:  %s%s%s\n", has_rdseed ? "RDSEED " : "", has_rdrand ? "RDRAND" : "none",
              trust_cpu ? "" : " (not trusted)");
    tb_printf(t, "CPU words:      %lu at boot\n", (unsigned long) st.cpu_words);
    tb_printf(t, "Jitter:         %lu samples, %lu bits\n", (unsigned long) st.jitter_samples,
              (unsigned long) st.jitter_bits);
    tb_printf(t, "Interrupts:     %lu fast pool dumps\n", (unsigned long) st.irq_dumps);
    tb_printf(t, "Input events:   %lu\n", (unsigned long) st.input_events);
    tb_printf(t, "Device bytes:   %lu\n", (unsigned long) st.device_bytes);
    tb_printf(t, "User bytes:     %lu\n", (unsigned long) st.user_bytes);
    tb_printf(t, "Reseeds:        %lu (last %lu ms ago), %lu extractions\n", (unsigned long) st.reseeds,
              (unsigned long) ((now - crng.reseeded_ns) / 1000000), (unsigned long) st.extracts);
}
