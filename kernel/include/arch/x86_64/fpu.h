#ifndef FPU_H
#define FPU_H

#include <types.h>
#include <mm/paging.h>

/*
 * x87, SSE and AVX registers of the threads. The kernel itself never uses them
 * (it is built with -mgeneral-regs-only): the registers of the running thread stay
 * in the CPU during interrupts and system calls, and the scheduler saves and
 * restores them when it switches thread.
 *
 * With AVX the state is an XSAVE area in the standard format: the 512 bytes of
 * FXSAVE (x87, SSE), a 64 byte header and the upper halves of ymm0-15. Programs see
 * AVX (AVX2, FMA, F16C need nothing more) through CPUID.OSXSAVE and XGETBV. The
 * AVX-512 state isn't enabled in XCR0, so programs don't use it. Without AVX:
 * FXSAVE, and the rest of the area is unused.
 */
#define FXSAVE_SIZE     512
#define FPU_STATE_SIZE  832     // 512 + 64 + 16 * 16 (checked against CPUID)
#define FPU_STATE_ALIGN 64

#define XFEATURE_X87    (1UL << 0)
#define XFEATURE_SSE    (1UL << 1)
#define XFEATURE_AVX    (1UL << 2)
#define XFEATURES       (XFEATURE_X87 | XFEATURE_SSE | XFEATURE_AVX)   // XCR0

extern int fpu_avx;             // AVX is on: states are XSAVE areas
extern int fpu_xsaveopt;        // the CPU has XSAVEOPT

void fpu_init();                // finds what the CPU has, then fpu_cpu_init
void fpu_cpu_init();            // CR0/CR4/XCR0 of this CPU (also the APs), registers reset
void *fpu_alloc();              // a new state (aligned), NULL if no memory
void fpu_free(void *state);
void fpu_copy_initial(void *state);

// The state in a signal frame (Linux layout, uc_mcontext.fpstate)
uint64_t fpu_frame_size();
void fpu_frame_save(void *to);  // the registers of this thread, to checked user memory
// Loads them from the program's frame; 0 if it isn't readable
int fpu_frame_restore(page_dir_t *dir, uint64_t from);

// state: a whole state made before (XSAVE leaves a part of the header as it is)
static inline void fpu_save(void *state) {
    if(fpu_avx)
        asm volatile("xsave64 (%0)" : : "r" (state), "a" ((uint32_t) XFEATURES), "d" (0) : "memory");
    else
        asm volatile("fxsave64 (%0)" : : "r" (state) : "memory");
}

/*
 * For the scheduler only. XSAVEOPT doesn't write what didn't change since the last
 * XRSTOR of this CPU if that was from the same address: the state must be the one
 * the thread's registers were loaded from, untouched since
 */
static inline void fpu_save_switch(void *state) {
    if(fpu_xsaveopt)
        asm volatile("xsaveopt64 (%0)" : : "r" (state), "a" ((uint32_t) XFEATURES), "d" (0) : "memory");
    else
        fpu_save(state);
}

static inline void fpu_restore(const void *state) {
    if(fpu_avx)
        asm volatile("xrstor64 (%0)" : : "r" (state), "a" ((uint32_t) XFEATURES), "d" (0) : "memory");
    else
        asm volatile("fxrstor64 (%0)" : : "r" (state) : "memory");
}

#endif
