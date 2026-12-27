/*
 * x87 / SSE / AVX state of the threads (kernel/include/arch/x86_64/fpu.h)
 */

#include <arch/x86_64/fpu.h>
#include <kmsg.h>
#include <mm/kheap.h>
#include <mm/uaccess.h>
#include <shared/string.h>

#define CR4_OSFXSR      (1UL << 9)
#define CR4_OSXMMEXCPT  (1UL << 10)
#define CR4_OSXSAVE     (1UL << 18)

// Bytes 464-511 of the FXSAVE area are free for software: Linux tells there what
// the frame holds (struct _fpx_sw_bytes), and puts a second magic after the state
#define FRAME_SW_OFFSET 464
#define FRAME_MAGIC1    0x46505853U
#define FRAME_MAGIC2    0x46505845U

typedef struct {
    uint32_t magic1;
    uint32_t extended_size;     // the state and magic2
    uint64_t xfeatures;
    uint32_t xstate_size;
    uint32_t padding[7];
} frame_sw_t;

_Static_assert(sizeof(frame_sw_t) == FXSAVE_SIZE - FRAME_SW_OFFSET, "Linux struct _fpx_sw_bytes");

int fpu_avx = 0;
int fpu_xsaveopt = 0;

// What every thread starts with. The XSAVE header is 0: everything in its reset state
static uint8_t initial[FPU_STATE_SIZE] __attribute__((aligned(FPU_STATE_ALIGN)));
static uint32_t mxcsr_mask;     // the bits this CPU takes, others fault

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t *r) {
    asm volatile("cpuid" : "=a" (r[0]), "=b" (r[1]), "=c" (r[2]), "=d" (r[3]) : "a" (leaf), "c" (sub));
}

static uint32_t *mxcsr_of(uint8_t *state) {
    return (uint32_t *) (state + 24);
}

static uint64_t *xsave_header(uint8_t *state) {
    return (uint64_t *) (state + FXSAVE_SIZE);
}

static void detect() {
    uint32_t r[4];
    cpuid(0, 0, r);
    if(r[0] < 0xD)
        return;
    cpuid(1, 0, r);
    if(!(r[2] & (1U << 26)) || !(r[2] & (1U << 28)))    // XSAVE, AVX
        return;
    cpuid(0xD, 0, r);
    if((r[0] & XFEATURES) != XFEATURES)
        return;
    cpuid(0xD, 2, r);           // size and offset of the AVX part
    if(r[1] + r[0] != FPU_STATE_SIZE)
        return;
    fpu_avx = 1;
    cpuid(0xD, 1, r);
    fpu_xsaveopt = r[0] & 1;
}

void fpu_init() {
    *(uint16_t *) initial = 0x37F;      // x87 control word after fninit
    *mxcsr_of(initial) = 0x1F80;        // SSE exceptions masked, round to nearest
    detect();
    fpu_cpu_init();

    uint8_t state[FPU_STATE_SIZE] __attribute__((aligned(FPU_STATE_ALIGN)));
    memset(state, 0, sizeof(state));
    fpu_save(state);
    mxcsr_mask = *(uint32_t *) (state + 28);
    if(mxcsr_mask == 0)
        mxcsr_mask = 0xFFBF;            // old CPUs: no DAZ
    printk(KERN_INFO "FPU: %s\n", !fpu_avx ? "SSE (FXSAVE)" :
           fpu_xsaveopt ? "SSE, AVX (XSAVEOPT)" : "SSE, AVX (XSAVE)");
}

/**
 * FPU/SSE/AVX control bits of this CPU (each AP when it starts) and a reset FPU
 */
void fpu_cpu_init() {
    uint64_t cr0, cr4;
    asm volatile("mov %%cr0, %0" : "=r" (cr0));
    cr0 &= ~((1UL << 2) | (1UL << 3));     // no emulation, no task switched trap
    cr0 |= (1UL << 1) | (1UL << 5);         // monitor coprocessor, native x87 errors (#MF)
    asm volatile("mov %0, %%cr0" : : "r" (cr0));
    asm volatile("mov %%cr4, %0" : "=r" (cr4));
    cr4 |= CR4_OSFXSR | CR4_OSXMMEXCPT;     // FXSAVE/SSE, SIMD exceptions (#XM)
    // Off if unused, whatever the firmware left: programs take it for "AVX is saved"
    cr4 = fpu_avx ? cr4 | CR4_OSXSAVE : cr4 & ~CR4_OSXSAVE;
    asm volatile("mov %0, %%cr4" : : "r" (cr4));
    if(fpu_avx)
        asm volatile("xsetbv" : : "c" (0), "a" ((uint32_t) XFEATURES), "d" (0));
    fpu_restore(initial);
}

void *fpu_alloc() {
    uint8_t *raw = kmalloc(FPU_STATE_SIZE + FPU_STATE_ALIGN + 8);
    if(raw == NULL)
        return NULL;
    uint8_t *state = (uint8_t *) (((uintptr_t) raw + 8 + FPU_STATE_ALIGN - 1) &
                                  ~(uintptr_t) (FPU_STATE_ALIGN - 1));
    ((void **) state)[-1] = raw;
    memcpy(state, initial, FPU_STATE_SIZE);
    return state;
}

void fpu_copy_initial(void *state) {
    memcpy(state, initial, FPU_STATE_SIZE);
}

void fpu_free(void *state) {
    if(state)
        kfree(((void **) state)[-1]);
}

uint64_t fpu_frame_size() {
    return fpu_avx ? FPU_STATE_SIZE + sizeof(uint32_t) : FXSAVE_SIZE;
}

int fpu_frame_save(void *to) {
    // On the stack (one per CPU at a time; the compiler aligns it whatever the rsp)
    uint8_t state[FPU_STATE_SIZE] __attribute__((aligned(FPU_STATE_ALIGN)));
    memset(state, 0, sizeof(state));
    fpu_save(state);
    if(!fpu_avx)
        return copy_to_user(to, state, FXSAVE_SIZE) == 0;
    // A handler may change the x87/SSE part without knowing the header
    xsave_header(state)[0] |= XFEATURE_X87 | XFEATURE_SSE;
    frame_sw_t *sw = (frame_sw_t *) (state + FRAME_SW_OFFSET);
    memset(sw, 0, sizeof(*sw));
    sw->magic1 = FRAME_MAGIC1;
    sw->extended_size = fpu_frame_size();
    sw->xfeatures = XFEATURES;
    sw->xstate_size = FPU_STATE_SIZE;
    uint32_t magic2 = FRAME_MAGIC2;
    return copy_to_user(to, state, FPU_STATE_SIZE) == 0 &&
           copy_to_user((uint8_t *) to + FPU_STATE_SIZE, &magic2, sizeof(magic2)) == 0;
}

int fpu_frame_restore(uint64_t from) {
    if(from & 15)
        return 0;
    uint8_t state[FPU_STATE_SIZE] __attribute__((aligned(FPU_STATE_ALIGN)));
    memset(state, 0, sizeof(state));
    if(copy_from_user(state, (void *) from, FXSAVE_SIZE) < 0)
        return 0;

    // The program can write anything there: what the CPU would refuse (a fault in
    // the kernel) is dropped
    if(fpu_avx) {
        frame_sw_t *sw = (frame_sw_t *) (state + FRAME_SW_OFFSET);
        uint64_t *header = xsave_header(state);
        uint64_t have = XFEATURE_X87 | XFEATURE_SSE;    // a frame of the FXSAVE part only
        uint32_t magic2 = 0;
        if(sw->magic1 == FRAME_MAGIC1 && sw->xstate_size == FPU_STATE_SIZE &&
           sw->extended_size == fpu_frame_size() &&
           copy_from_user(&magic2, (uint8_t *) from + FPU_STATE_SIZE, sizeof(magic2)) < 0)
            magic2 = 0;
        if(magic2 == FRAME_MAGIC2) {
            if(copy_from_user(state + FXSAVE_SIZE, (uint8_t *) from + FXSAVE_SIZE, FPU_STATE_SIZE - FXSAVE_SIZE) < 0)
                return 0;
            have = header[0] & sw->xfeatures & XFEATURES;
        }
        memset(header, 0, 64);
        header[0] = have;
    }
    *mxcsr_of(state) &= mxcsr_mask;
    fpu_restore(state);
    return 1;
}
