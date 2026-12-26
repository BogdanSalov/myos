// Memory objects (kernel/mm/memobj.c) against a plain model: random reads,
// writes, writes through mappings and clones, with a small frame allocator
#include <mm/memobj.h>
#include <mm/mm.h>
#undef PHYS_TO_VIRT
#define PHYS_TO_VIRT(p) ((void *) (p))
#include "memobj.c"

extern void *malloc(size_t);
extern void *aligned_alloc(size_t, size_t);
extern void free(void *);
extern int printf(const char *, ...);
extern void abort(void);
#define CHECK(x) do { if(!(x)) { printf("memobj test line %d\n", __LINE__); abort(); } } while(0)

static unsigned heap_live;
void *kmalloc(size_t n) { heap_live++; return malloc(n); }
void kfree(void *p) { if(p) heap_live--; free(p); }

// Frames: freed ones go back to malloc, so ASan sees a use after that
#define FRAMES 600
#define OWNERS 3            // few: pmm_ref often fails
static struct { void *page; unsigned refs; } frames[FRAMES];
static unsigned used, limit = FRAMES;
static int find(void *p) {
    for(int i = 0; i < FRAMES; i++)
        if(frames[i].page == p)
            return i;
    CHECK(0);
    return -1;
}
void *pmm_malloc(void) {
    if(used >= limit)
        return NULL;
    int i = find(NULL);
    frames[i].page = aligned_alloc(PAGE_SIZE, PAGE_SIZE);
    frames[i].refs = 1;
    used++;
    return frames[i].page;
}
void pmm_free(void *p) {
    int i = find(p);
    if(--frames[i].refs == 0) {
        free(p);
        frames[i].page = NULL;
        used--;
    }
}
void pmm_free_batch(void **p, size_t n) { while(n) pmm_free(p[--n]); }
int pmm_ref(void *p) { int i = find(p); return frames[i].refs < OWNERS && ++frames[i].refs; }
int pmm_shared(void *p) { return frames[find(p)].refs > 1; }
uint32_t get_max_blocks(void) { return MEMOBJ_KEEP + limit; }
uint32_t get_used_blocks(void) { return used + 1; }
void arch_clear_page(void *p) { memset(p, 0, PAGE_SIZE); }
void arch_copy_page(void *to, const void *from) { memcpy(to, from, PAGE_SIZE); }
void *page_table_malloc(void) { void *p = pmm_malloc(); if(p) arch_clear_page(p); return p; }
void page_table_free(void *p) { if(p) pmm_free(p); }
uint64_t spin_lock_irqsave(spinlock_t *l) { CHECK(!l->locked); l->locked = 1; return 0; }
void spin_unlock_irqrestore(spinlock_t *l, uint64_t f) { (void) f; l->locked = 0; }
void mutex_lock(mutex_t *m) { CHECK(!m->locked); m->locked = 1; }
void mutex_unlock(mutex_t *m) { m->locked = 0; }

// The objects, what PAGES of them should hold, and one mapping of each: 0 or frame |
// writable. The pages start at base[i]: 0 in small objects, else on both sides of
// the end of a page table
#define OBJECTS 12
#define PAGES 9
#define FAR (MEMOBJ_CHUNK - 4)
static memobj_t *obj[OBJECTS];
static unsigned base[OBJECTS];
static uint8_t model[OBJECTS][PAGES];       // the byte every byte of the page has
static uint64_t map[OBJECTS][PAGES];
static int id_of(memobj_t *o) {
    for(int i = 0; i < OBJECTS; i++)
        if(obj[i] == o)
            return i;
    CHECK(0);
    return -1;
}
void memobj_unmap_page(memobj_t *o, uint64_t index) {
    int i = id_of(o);
    if(index >= base[i])
        map[i][index - base[i]] = 0;
}
void memobj_write_protect(memobj_t *o, uint64_t first, uint64_t n) {
    int i = id_of(o);
    for(uint64_t p = 0; p < PAGES; p++)
        if(base[i] + p >= first && base[i] + p < first + n)
            map[i][p] &= ~1ULL;
}

static unsigned seed = 7;
static unsigned rnd(unsigned n) { seed = seed * 1664525U + 1013904223U; return (seed >> 8) % n; }

// An access through the mapping, like a program's: a fault when it isn't allowed
static uint8_t *touch(int i, unsigned p, int write) {
    if(!map[i][p] || (write && !(map[i][p] & 1))) {
        uint64_t phys;
        uint64_t f = spin_lock_irqsave(&mmap_lock);
        int r = memobj_page(obj[i], base[i] + p, write, &phys);
        spin_unlock_irqrestore(&mmap_lock, f);
        if(r < 0)
            return NULL;
        CHECK(r == 1 || !write);
        map[i][p] = phys | r;
    }
    return (uint8_t *) (map[i][p] & ~1ULL);
}

static void drop(int i) {
    memset(map[i], 0, sizeof(map[i]));
    memobj_put(obj[i]);
    obj[i] = NULL;
}

int main(void) {
    static uint8_t buf[PAGE_SIZE];
    unsigned clones = 0, failed = 0, discards = 0;
    for(unsigned step = 0; step < 200000; step++) {
        limit = step % 1000 < 900 ? FRAMES : used;      // sometimes no memory is left
        int i = rnd(OBJECTS), k = rnd(OBJECTS), p = rnd(PAGES), v = rnd(256);
        if(obj[i] == NULL) {
            base[i] = i % 2 ? FAR : 0;
            if((obj[i] = memobj_new((base[i] + PAGES) * PAGE_SIZE, MEMOBJ_RESERVE)))
                memset(model[i], 0, PAGES);
            continue;
        }
        uint8_t *m;
        switch(rnd(7)) {
            case 0:
                memset(buf, v, PAGE_SIZE);
                if(memobj_write(obj[i], buf, (base[i] + p) * PAGE_SIZE, PAGE_SIZE) == PAGE_SIZE)
                    model[i][p] = v;
                break;
            case 1:
                if(memobj_read(obj[i], buf, (base[i] + p) * PAGE_SIZE, PAGE_SIZE) == PAGE_SIZE)
                    CHECK(buf[0] == model[i][p] && buf[PAGE_SIZE - 1] == model[i][p]);
                break;
            case 2:
                if((m = touch(i, p, 1)))
                    memset(m, model[i][p] = v, PAGE_SIZE);
                break;
            case 3:
                if((m = touch(i, p, 0)))
                    CHECK(m[0] == model[i][p] && m[PAGE_SIZE - 1] == model[i][p]);
                break;
            case 4:
                if(k != i) {
                    if(obj[k])
                        drop(k);
                    unsigned first = rnd(PAGES), from = first ? base[i] + first : 0;
                    if(memobj_clone(obj[i], from, (base[i] + PAGES - from) * PAGE_SIZE, &obj[k]) < 0) {
                        failed++;
                        break;
                    }
                    clones++;
                    // Back to a whole object, so that every index works
                    memobj_t *part = obj[k];
                    CHECK(part->npages == base[i] + PAGES - from);
                    if(first) {
                        for(unsigned j = 0; j < PAGES - first; j++)
                            CHECK(memobj_read(part, buf, j * PAGE_SIZE, 1) < 1 || buf[0] == model[i][first + j]);
                        drop(k);
                    } else {
                        base[k] = base[i];
                        memcpy(model[k], model[i], PAGES);
                    }
                }
                break;
            case 5:     // munmap of a part of a private area
                if(rnd(4) == 0) {
                    int n = 1 + rnd(PAGES - p);
                    memset(&map[i][p], 0, n * sizeof(map[i][p]));
                    memobj_discard(obj[i], base[i] + p, n);
                    memset(&model[i][p], 0, n);
                    discards++;
                }
                break;
            default:
                if(rnd(8) == 0)
                    drop(i);
        }
    }
    limit = FRAMES;
    for(int i = 0; i < OBJECTS; i++)
        if(obj[i])
            drop(i);
    CHECK(clones > 1000 && failed > 10 && discards > 1000 && used == 0 && heap_live == 0);

    // Pinned pages stay where they are; contiguous objects have no clones
    memobj_t *o = memobj_new(PAGE_SIZE, 0), *c;
    memobj_pin(o);
    uint64_t at = memobj_pinned_page(o, 0);
    CHECK(at && memobj_clone(o, 0, PAGE_SIZE, &c) == -EBUSY && memobj_pinned_page(o, 0) == at);
    memobj_unpin(o);
    obj[0] = o;
    CHECK(memobj_clone(o, 0, PAGE_SIZE, &c) == 0 && !memobj_pinned_page(o, 1));
    memobj_put(c);
    memobj_put(o);
    o = memobj_new(PAGE_SIZE, MEMOBJ_FIXED);
    CHECK(memobj_clone(o, 0, PAGE_SIZE, &c) == -EINVAL);
    memobj_put(o);
    CHECK(used == 0 && heap_live == 0);
    printf("memory objects: %u clones against the model passed\n", clones);
    return 0;
}
