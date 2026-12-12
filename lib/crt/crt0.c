/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */


/*
 * Program entry point: the kernel starts programs at _start with the System V
 * initial stack: rsp -> argc, argv[0..argc-1], NULL, envp (the environment,
 * "NAME=value"), NULL, then the auxiliary vector (AT_* pairs). _start passes rsp
 * to __myos_start, which sets up the TLS block of the main thread (%fs, errno is
 * in it), then main's return value goes to exit()
 */

#include <lib/unistd.h>
#include <lib/stdlib.h>
#include <lib/system_calls.h>

extern int main();

#define AT_NULL     0
#define AT_PHDR     3
#define AT_PHNUM    5
#define PT_TLS      7

typedef struct {
    unsigned int p_type, p_flags;
    unsigned long p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} phdr_t;

/*
 * x86-64 TLS (variant II): the thread pointer (%fs:0) points to a small control
 * block whose first word is the thread pointer itself; the TLS data is just
 * below it, at tp - round_up(memsz, align)
 */
#define TCB_SIZE    64
static const char *tls_image;           // .tdata in the program (PT_TLS)
static unsigned long tls_filesz, tls_memsz, tls_align = 16, tls_offset;

unsigned long __tls_size() {
    return tls_align + tls_offset + TCB_SIZE;
}

void *__tls_init(void *block) {
    unsigned long base = ((unsigned long) block + tls_align - 1) & ~(tls_align - 1);
    char *tp = (char *) (base + tls_offset);
    char *data = tp - tls_offset;
    for(unsigned long i = 0; i < tls_offset + TCB_SIZE; i++)
        data[i] = 0;
    for(unsigned long i = 0; i < tls_filesz; i++)
        data[i] = tls_image[i];
    *(void **) tp = tp;                 // %fs:0: the thread pointer
    return tp;
}

static char main_tls[1024] __attribute__((aligned(64)));

static void tls_setup(char **envp) {
    while(*envp)
        envp++;
    unsigned long *aux = (unsigned long *) (envp + 1);
    phdr_t *ph = 0;
    unsigned long phnum = 0;
    for(; aux[0] != AT_NULL; aux += 2) {
        if(aux[0] == AT_PHDR)
            ph = (phdr_t *) aux[1];
        else if(aux[0] == AT_PHNUM)
            phnum = aux[1];
    }
    for(unsigned long i = 0; ph && i < phnum; i++) {
        if(ph[i].p_type != PT_TLS)
            continue;
        tls_image = (const char *) ph[i].p_vaddr;
        tls_filesz = ph[i].p_filesz;
        tls_memsz = ph[i].p_memsz;
        if(ph[i].p_align > tls_align)
            tls_align = ph[i].p_align;
    }
    tls_offset = (tls_memsz + tls_align - 1) & ~(tls_align - 1);
    void *block = main_tls;
    if(__tls_size() > sizeof(main_tls)) {
        // A big TLS: from the heap (brk without errno, nothing else ran yet;
        // malloc's sbrk asks the kernel for the break again)
        long p = __syscall_raw(SYS_BRK, 0, 0, 0);
        long end = p + (long) __tls_size();
        if(__syscall_raw(SYS_BRK, end, 0, 0) != end)
            __syscall_raw(SYS_EXIT_GROUP, 127, 0, 0);
        block = (void *) p;
    }
    if(__syscall_raw(SYS_ARCH_PRCTL, ARCH_SET_FS, (long) __tls_init(block), 0) < 0)
        __syscall_raw(SYS_EXIT_GROUP, 127, 0, 0);
}

// Constructors (lib/user.ld: .preinit_array, .init_array), in order
typedef void (*init_fn_t)(void);
extern init_fn_t __preinit_array_start[] __attribute__((weak, visibility("hidden")));
extern init_fn_t __preinit_array_end[] __attribute__((weak, visibility("hidden")));
extern init_fn_t __init_array_start[] __attribute__((weak, visibility("hidden")));
extern init_fn_t __init_array_end[] __attribute__((weak, visibility("hidden")));

static void run_constructors() {
    for(init_fn_t *f = __preinit_array_start; f < __preinit_array_end; f++)
        (*f)();
    for(init_fn_t *f = __init_array_start; f < __init_array_end; f++)
        (*f)();
}

void __myos_start(long *sp) {
    long argc = sp[0];
    char **argv = (char **) (sp + 1);
    char **envp = argv + argc + 1;
    tls_setup(envp);
    environ = envp;
    run_constructors();
    exit(main((int) argc, argv, envp));
}

asm(".section .text\n"
    ".global _start\n"
    "_start:\n"
    "    xorq %rbp, %rbp\n"
    "    movq %rsp, %rdi\n"           // argc, argv, envp, auxv
    "    andq $-16, %rsp\n"        // 16 bytes alignment required by the ABI
    "    call __myos_start\n"
    "    ud2\n");
