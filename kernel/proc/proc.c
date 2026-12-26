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


#include <drivers/random.h>
#include <proc/spinlock.h>
#include <shared/sysinfo.h>
#include <fs/vfs.h>
#include <proc/proc.h>
#include <drivers/io.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/tss.h>
#include <elf.h>
#include <drivers/video.h>
#include <proc/sched.h>
#include <arch/x86_64/hal.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <arch/x86_64/fpu.h>
#include <mm/kstack.h>
#include <proc/signal.h>
#include <arch/x86_64/clock.h>
#include <proc/atomic.h>
#include <arch/x86_64/percpu.h>
#include <mm/mmap.h>
#include <shared/fcntl.h>
#include <fs/tty.h>
#include <proc/init.h>
#include <proc/waitq.h>
#include <panic.h>
#include <drivers/cpu.h>
#include <proc/futex.h>
#include <proc/handle.h>
#include <proc/task.h>
#include <proc/subject.h>
#include <myos_paths.h>

static int exec_single_thread(process_t *p);

#define MAX_ARGS            64                  // like EXEC_MAX_ARGS of execve
#define USER_STACK_START    16                  // pages mapped at the start (64KB)

// Maximum size of the heap of a program (malloc runs in the program, with sbrk)
#define USER_HEAP_MAX   (256 * 1024 * 1024)

/*
 * Process address space (user part)
 * |--------- image_base (>= 8MB) --------|
 * |            program image             |
 * |  (dynamic program: unmapped page,    |
 * |   then the dynamic linker, AT_BASE)  |
 * |------ image_base + image_size -------|
 * |          guard page (unmapped)       |
 * |  room for the stack (USER_STACK_MAX) |  pages mapped on the first use (page fault)
 * |----------- stack_low ----------------|
 * |       user stack (mapped pages)      |  USER_STACK_START pages at the start
 * |---------------- esp -----------------|  stack_limit
 * |          guard page (unmapped)       |
 * |-------------- user heap -------------|  USER_HEAP_SIZE, grows up to USER_HEAP_MAX
 * |--------------------------------------|
 * |     mmap areas (MMAP_BASE: 16 TB)    |  kernel/mm/mmap.c, up to MMAP_END
 * |--------------------------------------|
 * Every thread also has a kernel stack (kernel/mm/kstack.c, with guard pages).
 */

/**
 * Builds the first interrupt frame of a thread on its kernel stack:
 * the first task switch to the thread "returns" to rip with these registers
 */
uint64_t build_thread_frame(thread_t *thread, uint64_t rip, uint64_t rsp, int user, uint64_t arg1, uint64_t arg2) {
    struct regs *r = (struct regs *) (thread->stack_kernel_limit - sizeof(struct regs));
    memset(r, 0, sizeof(struct regs));
    r->rip = rip;
    r->rsp = rsp;
    r->rflags = 0x202;                      // interrupts enabled
    r->rdi = arg1;
    r->rsi = arg2;
    if(user) {
        r->cs = GDT_USER_CODE | 3;
        r->ss = GDT_USER_DATA | 3;
    } else {
        r->cs = GDT_KERNEL_CODE;
        r->ss = GDT_KERNEL_DATA;
    }
    return (uint64_t) r;
}

void free_thread(thread_t *thread) {
    if(thread == NULL)
        return;
    task_thread_free(thread);
    kstack_free(thread->kernel_stack);
    fpu_free(thread->fpu);
    kfree(thread);
}

/**
 * A new process_t: zeroed, with its locks (the main thread is its live thread)
 */
void proc_init_struct(process_t *p) {
    memset(p, 0, sizeof(process_t));
    spinlock_init(&p->fd_lock, "fd table");
    spinlock_init(&p->brk_lock, "brk");
    spinlock_init(&p->h_lock, "handles");
    static const mutex_t mm_init = MUTEX_INIT;
    p->mm_lock = mm_init;
    p->live_threads = 1;
    p->umask = 022;
}

/**
 * Closes the files of a process. Each file is taken out of the table under the
 * scheduler lock, so two threads closing the same process never close a file twice
 */
static void close_files(process_t *proc) {
    // Handles first: objects whose last handle goes tell their peers now
    handle_table_release(proc, 1);
    for(int i = 0; i < PROC_MAX_FILES; i++) {
        uint64_t flags = sched_lock_irqsave();
        vfile_t *f = proc->files[i];
        proc->files[i] = NULL;
        proc->fd_flags[i] = 0;
        sched_unlock_irqrestore(flags);
        if(f)
            vfs_close(f);
    }
}

/**
 * Removes the processes started by h_process_spawn that ended with no handle
 * left to them: nobody will wait for them (kernel/proc/task.c). Their files, handles
 * and mappings went already when they ended (exit_release); what is left is
 * the memory a process can't free itself while it runs on it: its kernel
 * stack, its page tables, the process_t. Called by the "reaper" thread
 */
static void proc_autoreap() {
    while(1) {
        process_t *z = NULL;
        uint64_t flags = sched_lock_irqsave();
        process_t *p = sched_first();
        int n = get_nproc();
        for(int i = 0; i < n && z == NULL; i++, p = p->next) {
            if(task_reap_ready(p)) {
                z = p;
                __atomic_add_fetch(&z->refs, 1, __ATOMIC_ACQ_REL);
            }
        }
        sched_unlock_irqrestore(flags);
        if(z == NULL)
            break;
        proc_remove(z);
    }
}

/*
 * The last thread of p, in its own context, before p stops: what other
 * processes can see goes now, like in Linux's do_exit. Handles (a channel's
 * peer sees PEER_CLOSED), descriptors (a pipe's reader sees the end), mappings
 * (shared file pages written back, /dev/fb gives the screen back). Nobody has
 * to wait for the process for that. May sleep (filesystem locks)
 */
static void exit_release(process_t *p) {
    close_files(p);
    mutex_lock(&p->mm_lock);
    vm_area_t *list = mmap_detach(p);
    mutex_unlock(&p->mm_lock);
    mmap_release(list, p->pdir);
}

// Files, mappings, address space: may sleep (filesystem locks)
static void release_resources(process_t *proc) {
    close_files(proc);
    mmap_release(mmap_detach(proc), proc->pdir);
    if(proc->pdir && proc->pdir != get_kern_directory())
        delete_address_space(proc->pdir);
    proc->pdir = NULL;
}

// The threads and the process_t: only spinlocks (proc_put may run anywhere)
static void free_struct(process_t *proc) {
    thread_t *thread = proc->thread_list;
    for(int i = 0; thread != NULL && i < (proc->threads ? proc->threads : 1); i++) {
        thread_t *next = thread->next;
        free_thread(thread);
        if(next == thread)
            break;
        thread = next;
    }
    task_proc_free(proc);
    subject_put(proc->subject);
    kfree(proc);
}

static void free_proc(process_t *proc) {
    release_resources(proc);
    free_struct(proc);
}

void proc_put(process_t *p) {
    if(p && __atomic_sub_fetch(&p->refs, 1, __ATOMIC_ACQ_REL) == 0)
        free_struct(p);
}

/**
 * Maps the user stack of a thread; the heap starts empty after it and grows with
 * sbrk (the process address space must be active)
 */
static int build_stack_heap(thread_t *thread, proc_image_t *img, page_dir_t *pdir) {
    uintptr_t stack_bottom = img->image_base + img->image_size + PAGE_SIZE;
    thread->stack_limit = stack_bottom + USER_STACK_MAX;
    thread->stack_low = thread->stack_limit - USER_STACK_START * PAGE_SIZE;
    if(!vmm_map_zero_range(pdir, thread->stack_low, USER_STACK_START,
                           PAGE_PRESENT | PAGE_RW | PAGE_USER | vmm_nx_flag()))
        return 0;
    thread->esp = thread->stack_limit;
    
    // Guard page, then the heap (nothing mapped yet)
    img->heap = thread->stack_limit + PAGE_SIZE;
    img->heap_limit = img->heap;
    return 1;
}

// Environment of the programs started by the kernel (the shell by init)
static char default_env[] = "PATH=" MYOS_PATH "\0HOME=/\0SHELL=" MYOS_SH "\0TERM=myos\0";

/*
 * The initial stack of a program (System V x86_64 ABI, like Linux): at the entry
 * point rsp is 16-byte aligned and points to
 *     argc
 *     argv[0] .. argv[argc - 1], NULL
 *     envp[0] .. envp[k - 1], NULL
 *     auxv: (type, value) pairs ending with AT_NULL
 * followed (higher) by the strings and data the pointers refer to. The C
 * library's _start reads everything from there; the registers are 0 (rdx = 0:
 * no function for atexit from a dynamic linker)
 */
#define AT_NULL         0
#define AT_PHDR         3
#define AT_PHENT        4
#define AT_PHNUM        5
#define AT_PAGESZ       6
#define AT_BASE         7
#define AT_FLAGS        8
#define AT_ENTRY        9
#define AT_UID          11
#define AT_EUID         12
#define AT_GID          13
#define AT_EGID         14
#define AT_PLATFORM     15
#define AT_HWCAP        16
#define AT_CLKTCK       17
#define AT_SECURE       23
#define AT_RANDOM       25
#define AT_HWCAP2       26
#define AT_EXECFN       31
#define AT_MINSIGSTKSZ  51
#define N_AUXV          20      // pairs, AT_NULL included

#define USER_CLK_TCK    100     // times() / sysconf(_SC_CLK_TCK) units
#define USER_MINSIGSTKSZ 2048   // room a signal frame needs (frame + FPU state)

// 16 bytes for AT_RANDOM (stack protector, pointer guard): from the kernel CRNG
static void aux_random(uint8_t *out) {
    get_random_bytes(out, 16);
}

// AT_HWCAP on x86: CPUID.1:EDX
static uint64_t aux_hwcap() {
    uint32_t a, b, c, d;
    asm volatile("cpuid" : "=a" (a), "=b" (b), "=c" (c), "=d" (d) : "a" (1), "c" (0));
    return d;
}

// Puts len bytes below *sp (rounded down to align): their user address
static uintptr_t stack_put(uintptr_t *sp, const void *data, uint64_t len, uintptr_t align) {
    *sp = (*sp - len) & ~(align - 1);
    memcpy((void *) *sp, data, len);
    return *sp;
}

/**
 * Builds the initial stack (see above) of a program: the arguments args[0..n-1]
 * (lens without the 0), the environment env (strings one after the other, an
 * empty one at the end; NULL: default_env) and the auxiliary vector of the
 * image img loaded from image (the ELF file, for the program headers when they
 * are not in a loaded segment). execfn: the file name (AT_EXECFN).
 * The process address space must be active. Sets thread->esp
 */
static int stack_fill(thread_t *thread, proc_image_t *img, uint8_t *image, uint64_t file_size, const char *execfn,
                      char **args, int *lens, int n, char *env) {
    uintptr_t sp = thread->stack_limit;
    uintptr_t limit = thread->stack_limit - USER_STACK_START * PAGE_SIZE / 2;
    elf_header_t *eh = (elf_header_t *) image;
    uint64_t phnum = eh->entry_number_prog_header;
    uint64_t phsize = phnum * sizeof(program_header_t);
    if(phnum > 64 || eh->program_header + phsize > file_size)
        return 0;
    if(env == NULL)
        env = default_env;
    int env_size = 0, nenv = 0;
    while(env[env_size] && nenv < PROC_MAX_ENV) {
        env_size += strlen(env + env_size) + 1;
        nenv++;
    }
    if(env_size > PROC_ENV_SIZE)
        return 0;
    uint64_t execfn_len = strlen(execfn) + 1;
    if(execfn_len > VFS_PATH_LEN)
        return 0;
    // Everything must fit in the half of the first stack pages
    uint64_t need = phsize + 16 + sizeof("x86_64") + execfn_len + env_size + 64 +
                    (1 + (n + 1) + (nenv + 1) + 2 * N_AUXV) * sizeof(uint64_t);
    for(int i = 0; i < n; i++)
        need += lens[i] + 1;
    if(need > thread->stack_limit - limit)
        return 0;

    // The data the vectors point to, from the top
    uintptr_t phdr = img->phdr;
    if(phdr == 0)       // the headers are not in a loaded segment: a copy
        phdr = stack_put(&sp, image + eh->program_header, phsize, 8);
    uint8_t rnd[16];
    aux_random(rnd);
    uintptr_t random = stack_put(&sp, rnd, 16, 16);
    uintptr_t platform = stack_put(&sp, "x86_64", sizeof("x86_64"), 1);
    uintptr_t execfn_at = stack_put(&sp, execfn, execfn_len, 1);
    uintptr_t env_strings = stack_put(&sp, env, env_size, 1);
    for(int i = n - 1; i >= 0; i--) {
        sp -= lens[i] + 1;
        memcpy((void *) sp, args[i], lens[i]);
        ((char *) sp)[lens[i]] = 0;
    }
    uintptr_t arg_strings = sp;

    // argc, argv, envp, auxv: one block from a 16-byte aligned rsp
    uint64_t words = 1 + (n + 1) + (nenv + 1) + 2 * N_AUXV;
    sp = (sp - words * sizeof(uint64_t)) & ~(uintptr_t) 15;
    uint64_t *w = (uint64_t *) sp;
    *w++ = n;
    for(int i = 0, off = 0; i < n; i++) {
        *w++ = arg_strings + off;
        off += lens[i] + 1;
    }
    *w++ = 0;
    for(int i = 0, off = 0; i < nenv; i++) {
        *w++ = env_strings + off;
        off += strlen(env + off) + 1;
    }
    *w++ = 0;
    uint64_t auxv[2 * N_AUXV] = {
        AT_PHDR, phdr, AT_PHENT, sizeof(program_header_t), AT_PHNUM, phnum,
        AT_PAGESZ, PAGE_SIZE, AT_BASE, img->interp_base, AT_FLAGS, 0, AT_ENTRY, img->entry,
        AT_UID, 0, AT_EUID, 0, AT_GID, 0, AT_EGID, 0, AT_SECURE, 0,
        AT_PLATFORM, platform, AT_HWCAP, aux_hwcap(), AT_HWCAP2, 0, AT_CLKTCK, USER_CLK_TCK,
        AT_RANDOM, random, AT_EXECFN, execfn_at, AT_MINSIGSTKSZ, USER_MINSIGSTKSZ, AT_NULL, 0
    };
    memcpy(w, auxv, sizeof(auxv));
    thread->esp = sp;
    // Most programs use little of it: one page to start with, the others come
    // back on the first touch (proc_stack_fault)
    uintptr_t keep = (sp & ~(uintptr_t) (PAGE_SIZE - 1)) - PAGE_SIZE;
    if(keep > thread->stack_low) {
        vmm_unmap_range(get_page_directory(), thread->stack_low, keep);
        thread->stack_low = keep;
    }
    return 1;
}

/**
 * Splits the argument string of spawn ("a b \"c d\"") and copies it with the
 * program name (argv[0]) and the environment to the user stack
 */
static int heap_fill(thread_t *thread, proc_image_t *img, uint8_t *image, uint64_t file_size, char *name,
                     char *arguments, char *env) {
    char *args[MAX_ARGS];
    int lens[MAX_ARGS];
    int n = 0;
    args[n] = name;
    lens[n++] = strlen(name);
    
    while(arguments && *arguments && n < MAX_ARGS) {
        if(*arguments == ' ') {
            arguments++;
            continue;
        }
        // "quoted arguments" can contain spaces
        char end = ' ';
        if(*arguments == '"') {
            end = '"';
            arguments++;
        }
        int strl = 0;
        while(arguments[strl] && arguments[strl] != end)
            strl++;
        args[n] = arguments;
        lens[n++] = strl;
        arguments += strl;
        if(*arguments == '"')
            arguments++;
    }
    return stack_fill(thread, img, image, file_size, name, args, lens, n, env);
}

static spinlock_t stack_grow_lock = SPINLOCK_INIT("stack grow");

/**
 * The stack grows on demand: a program (or a system call for it) touched the
 * address addr below the mapped part of its stack. Maps the pages from there up
 * to the stack. Returns 1 if the access can be retried, 0 if the address is not
 * in the room of the stack (or there is no memory)
 */
int proc_stack_fault(page_dir_t *pdir, uint64_t addr) {
    process_t *cur = get_cur_proc();
    if(cur == NULL || proc_is_kernel(cur) || cur->pdir != pdir)
        return 0;
    thread_t *t = cur->thread_list;
    uintptr_t bottom = t->stack_limit - USER_STACK_MAX;
    if(addr < bottom || addr >= t->stack_low)
        return 0;
    uintptr_t first = addr & ~(uintptr_t) (PAGE_SIZE - 1);
    uint64_t flags = spin_lock_irqsave(&stack_grow_lock);
    for(uintptr_t page = t->stack_low - PAGE_SIZE; page >= first; page -= PAGE_SIZE) {
        if(!vmm_map(pdir, page, PAGE_PRESENT | PAGE_RW | PAGE_USER | vmm_nx_flag())) {
            spin_unlock_irqrestore(&stack_grow_lock, flags);
            return 0;
        }
        t->stack_low = page;
    }
    spin_unlock_irqrestore(&stack_grow_lock, flags);
    return 1;
}

/**
 * The address is in the guard page below the room of the stack: the stack is full
 */
int proc_stack_overflow(uint64_t addr) {
    process_t *cur = get_cur_proc();
    if(cur == NULL || proc_is_kernel(cur))
        return 0;
    uintptr_t bottom = cur->thread_list->stack_limit - USER_STACK_MAX;
    return addr >= bottom - PAGE_SIZE && addr < bottom;
}

// The break reserves addresses. Serialize first touch with shrink and fork.
int proc_heap_fault(page_dir_t *pdir, uintptr_t addr) {
    process_t *p = get_cur_proc();
    if(!p || proc_is_kernel(p) || pdir != p->pdir || addr < p->mem.heap)
        return 0;
    uintptr_t page = addr & ~(uintptr_t)(PAGE_SIZE - 1);
    uint64_t f = spin_lock_irqsave(&p->brk_lock);
    int ok = 0;
    if(page >= p->mem.heap && page < p->mem.heap_limit) {
        uint64_t *pte = vmm_pte(pdir, page);
        ok = (pte && (*pte & PAGE_PRESENT)) ||
             vmm_map(pdir, page, PAGE_PRESENT | PAGE_RW | PAGE_USER | vmm_nx_flag());
    }
    spin_unlock_irqrestore(&p->brk_lock, f);
    return ok;
}

// mm_lock serializes break changes with fork and other address-space changes.
// First touch only takes brk_lock. Publish the smaller limit before unmapping
// so it cannot repopulate a removed page. Keep IRQs enabled for the long walk.
static int64_t sbrk_locked(process_t *cur, int64_t increment) {
    proc_image_t *t = &cur->mem;
    uintptr_t old = t->heap_limit;
    if(increment == 0)
        return old;
    if(increment > 0) {
        if((uint64_t)increment > USER_HEAP_MAX - (old - t->heap))
            return -1;
    } else if(0 - (uint64_t)increment > old - t->heap) {
        return -1;
    }
    uintptr_t end = old + increment;
    uint64_t lock = spin_lock_irqsave(&cur->brk_lock);
    t->heap_limit = end;
    spin_unlock_irqrestore(&cur->brk_lock, lock);
    uintptr_t first = (end + PAGE_SIZE - 1) & ~(uintptr_t)(PAGE_SIZE - 1);
    if(first < old)
        vmm_unmap_range(cur->pdir, first, (old + PAGE_SIZE - 1) & ~(uintptr_t)(PAGE_SIZE - 1));
    return old;
}

/**
 * Moves the end of the heap of the current program (sbrk). Returns the old end,
 * -1 on error. The heap can be at most USER_HEAP_MAX bytes
 */
int64_t proc_sbrk(int64_t increment) {
    process_t *cur = get_cur_proc();
    if(cur == NULL || proc_is_kernel(cur))
        return -1;
    // The threads share the heap: one sbrk at a time
    mutex_lock(&cur->mm_lock);
    int64_t r = sbrk_locked(cur, increment);
    mutex_unlock(&cur->mm_lock);
    return r;
}

/**
 * brk(addr): moves the end of the heap to addr in one step (the threads share
 * it). Returns the end after the call: addr, or the old end if it can't move
 */
int64_t proc_brk(uint64_t addr) {
    process_t *cur = get_cur_proc();
    if(cur == NULL || proc_is_kernel(cur))
        return -1;
    mutex_lock(&cur->mm_lock);
    int64_t now = (int64_t) cur->mem.heap_limit;
    if(addr != 0 && addr < USER_SPACE_END && sbrk_locked(cur, (int64_t) (addr - (uint64_t) now)) >= 0)
        now = (int64_t) addr;
    mutex_unlock(&cur->mm_lock);
    return now;
}

/**
 * Starts a new process from an executable file
 * Returns the process id, PROC_STOPPED on error
 */
int start_proc(char *name, char *arguments, int background, int parent_pid, char *cwd) {
    int err;
    return start_proc_ex(name, arguments, background, parent_pid, cwd, NULL, 0, &err);
}

/**
 * stdio: stdin, stdout, stderr of the new process (shared with the caller), NULL
 * to open /dev/console. pgid: process group to join, 0 for a new one (its own pid).
 * *err: why it failed (negative errno)
 */
int start_proc_ex(char *name, char *arguments, int background, int parent_pid, char *cwd,
                  void **stdio, int pgid, int *err) {
    return start_proc_env(name, arguments, background, parent_pid, cwd, stdio, pgid, NULL, err);
}

int start_proc_env(char *name, char *arguments, int background, int parent_pid, char *cwd,
                   void **stdio, int pgid, char *env, int *err) {
    return start_proc_full(name, arguments, background, parent_pid, cwd, stdio, pgid, env, NULL, err);
}

/**
 * start_proc_env, and with ctty (a tty_t *) not NULL the program leads a new
 * session whose controlling terminal is ctty (init: a shell on the serial line)
 */
int start_proc_full(char *name, char *arguments, int background, int parent_pid, char *cwd,
                    void **stdio, int pgid, char *env, void *ctty, int *err) {
    return start_proc_opts(name, arguments, background, parent_pid, cwd, stdio, pgid, env, ctty, NULL, err);
}

int start_proc_opts(char *name, char *arguments, int background, int parent_pid, char *cwd,
                    void **stdio, int pgid, char *env, void *ctty, const proc_start_opts_t *o, int *err) {
    *err = -ENOMEM;
    process_t *proc = (process_t *) kmalloc(sizeof(process_t));
    if(proc == NULL) {
        printk(KERN_INFO "Out of kernel memory\n");
        return PROC_STOPPED;
    }
    proc_init_struct(proc);
    proc->subject = subject_get(o && o->set_subject ? o->subject : subject_current());
    // Name: the file name without the directories
    char *base = name;
    for(char *c = name; *c; c++)
        if(*c == '/')
            base = c + 1;
    strncpy(proc->name, base, sizeof(proc->name) - 1);
    proc->name[sizeof(proc->name) - 1] = 0;
    proc->state = PROC_NEW;
    proc->background = background;
    proc->start_ticks = get_total_ticks();
    // The program starts in the directory of the one that started it
    strncpy(proc->cwd, cwd ? cwd : "", sizeof(proc->cwd) - 1);
    proc->parent_pid = parent_pid;
    
    proc->pdir = create_address_space();
    if(!proc->pdir) {
        printk(KERN_INFO "Failed creating the address space\n");
        free_proc(proc);
        return PROC_STOPPED;
    }
    
    proc->thread_list = create_thread();
    if(proc->thread_list == NULL) {
        printk(KERN_INFO "Out of kernel memory\n");
        free_proc(proc);
        return PROC_STOPPED;
    }
    thread_t *thread = proc->thread_list;
    thread->main = 1;
    thread->parent = (void *) proc;
    
    // Read the executable into kernel memory
    uint64_t file_size = 0;
    pc_key_t key;
    uint8_t *image = load_elf_file(name, &file_size, &key);
    if(image == NULL) {
        printk(KERN_INFO "Error loading file\n");
        *err = -ENOENT;
        free_proc(proc);
        return PROC_STOPPED;
    }
    elf_header_t *eh = (elf_header_t *) image;
    if(!elf_validate(eh, file_size)) {
        free_elf_file(image, file_size);
        *err = -ENOEXEC;
        free_proc(proc);
        return PROC_STOPPED;
    }
    // The dynamic linker and the cached pages now: nothing may sleep with preemption off
    elf_prep_t *prep;
    int lerr = elf_prepare(image, file_size, &key, name, &prep);
    if(lerr < 0) {
        free_elf_file(image, file_size);
        *err = lerr;
        free_proc(proc);
        return PROC_STOPPED;
    }
    
    // Fill the new address space: switch to it with preemption off (the scheduler
    // would put back the address space of this process)
    preempt_disable();
    page_dir_t *prev = get_page_directory();
    change_page_directory(proc->pdir);
    
    lerr = load_elf_relocate(thread, &proc->mem, proc->pdir, image, file_size, prep);
    int ok = lerr == 0;
    if(ok && !build_stack_heap(thread, &proc->mem, proc->pdir)) {
        printk(KERN_INFO "Failed allocating memory for the stack\n");
        ok = 0;
    }
    if(ok && (o && o->args ? !stack_fill(thread, &proc->mem, image, file_size, name, o->args, o->lens,
                                         o->nargs, env)
                           : !heap_fill(thread, &proc->mem, image, file_size, name, arguments, env))) {
        printk(KERN_INFO "Failed allocating memory for the arguments\n");
        ok = 0;
    }
    
    change_page_directory(prev);
    preempt_enable();
    free_elf_file(image, file_size);
    elf_prepare_put(prep);
    
    if(!ok) {
        *err = lerr ? lerr : -ENOMEM;
        free_proc(proc);
        return PROC_STOPPED;
    }

    // stdin, stdout, stderr: the caller's, or the system console
    if(stdio) {
        for(int i = 0; i < PROC_STDIO; i++)
            proc->files[i] = stdio[i] ? vfs_dup((vfile_t *) stdio[i]) : NULL;
    } else {
        vfile_t *tty = vfs_open("/dev/console", "r+", NULL);
        for(int i = 0; i < PROC_STDIO && tty; i++)
            proc->files[i] = (i == 0) ? tty : vfs_dup(tty);
    }
    
    // _start finds argc, argv, envp and auxv on the stack; the registers are 0
    thread->esp_kernel = build_thread_frame(thread, thread->eip, thread->esp, 1, 0, 0);
    
    proc->threads = 1;
    thread->state = PROC_ACTIVE;
    proc->state = PROC_ACTIVE;
    
    proc->pgid = (pgid > 0) ? pgid : thread->pid;
    // The session and terminal of the program that starts it
    process_t *starter = get_cur_proc();
    if(ctty) {
        proc->pgid = proc->sid = thread->pid;
        tty_make_ctty(proc, (tty_t *) ctty);
    } else if(starter && !proc_is_kernel(starter)) {
        proc->sid = starter->sid;
        proc->ctty = starter->ctty;
        proc->ctty_gen = starter->ctty_gen;
    }
    if(o && o->setup) {
        int serr = o->setup(proc, o->ctx);
        if(serr < 0) {
            *err = serr;
            free_proc(proc);
            return PROC_STOPPED;
        }
    }
    sched_add_proc(proc);
    *err = 0;
    return thread->pid;
}

/**
 * fork(): a copy of the current program. r is the frame of its system call: the
 * child returns from the same call with 0 in rax. The memory is shared copy-on-write
 * (kernel/arch/x86_64/vmm.c), the open files are shared (like dup), the signal handlers and the
 * blocked signals are kept; pending signals and the alarm are not.
 * Returns the child's pid, or -errno
 */
static int fork_common(struct regs *r, int vfork) {
    process_t *me = get_cur_proc();
    if(me == NULL || proc_is_kernel(me))
        return -EPERM;
    process_t *proc = (process_t *) kmalloc(sizeof(process_t));
    if(proc == NULL)
        return -ENOMEM;
    proc_init_struct(proc);
    proc->subject = subject_get(me->subject);
    memcpy(proc->name, me->name, sizeof(proc->name));
    proc->state = PROC_NEW;
    proc->background = me->background;
    proc->start_ticks = get_total_ticks();
    memcpy(proc->cwd, me->cwd, sizeof(proc->cwd));
    proc->parent_pid = me->thread_list->pid;
    proc->pgid = me->pgid;
    proc->sid = me->sid;
    proc->ctty = me->ctty;
    proc->ctty_gen = me->ctty_gen;
    proc->umask = me->umask;
    proc->vfork_pending = vfork;
    thread_t *parent_thread = get_cur_thread();
    memcpy(proc->sig_handler, me->sig_handler, sizeof(proc->sig_handler));
    memcpy(proc->sig_restorer, me->sig_restorer, sizeof(proc->sig_restorer));
    memcpy(proc->sig_flags, me->sig_flags, sizeof(proc->sig_flags));
    memcpy(proc->sig_act_mask, me->sig_act_mask, sizeof(proc->sig_act_mask));
    
    thread_t *parent = me->thread_list;
    thread_t *thread = create_thread();
    if(thread == NULL) {
        subject_put(proc->subject);
        kfree(proc);
        return -ENOMEM;
    }
    proc->thread_list = thread;
    thread->main = 1;
    thread->parent = (void *) proc;
    thread->time = parent->time;
    thread->sig_mask = parent_thread->sig_mask;     // the forking thread's mask
    thread->alt_sp = parent_thread->alt_sp;         // and its sigaltstack
    thread->alt_size = parent_thread->alt_size;
    thread->fs_base = parent_thread->fs_base;       // its TLS (the memory is copied)
    sched_copy_affinity(thread, parent_thread);
    thread->eip = parent->eip;
    thread->esp = parent->esp;
    thread->stack_limit = parent->stack_limit;
    thread->stack_low = parent->stack_low;
    // The program's FPU/SSE/AVX registers are in the CPU (the kernel doesn't use them)
    fpu_save(thread->fpu);
    
    // Only the calling thread goes to the child (POSIX). The heap can't move
    // meanwhile; the other threads may still touch their memory (fork in a
    // threaded program copies what is mapped at this moment)
    mutex_lock(&me->mm_lock);
    uint64_t bl = spin_lock_irqsave(&me->brk_lock);
    proc->mem = me->mem;
    spin_unlock_irqrestore(&me->brk_lock, bl);
    proc->pdir = vmm_fork_address_space(me->pdir);
    int copied = proc->pdir && mmap_fork(me, proc) == 0;
    mutex_unlock(&me->mm_lock);
    if(!copied) {
        free_proc(proc);
        return -ENOMEM;
    }
    
    uint64_t fl = spin_lock_irqsave(&me->fd_lock);
    for(int i = 0; i < PROC_MAX_FILES; i++) {
        if(me->files[i]) {
            proc->files[i] = vfs_dup((vfile_t *) me->files[i]);
            proc->fd_flags[i] = me->fd_flags[i];
        }
    }
    spin_unlock_irqrestore(&me->fd_lock, fl);
    
    // The child "returns" from the system call with the parent's registers
    struct regs *cr = (struct regs *) (thread->stack_kernel_limit - sizeof(struct regs));
    *cr = *r;
    cr->rax = 0;
    thread->esp_kernel = (uint64_t) cr;
    
    proc->threads = 1;
    thread->state = PROC_ACTIVE;
    proc->state = PROC_ACTIVE;
    int pid = thread->pid;
    sched_add_proc(proc);
    return pid;
}

int proc_fork(struct regs *r) {
    return fork_common(r, 0);
}

/**
 * vfork / clone(CLONE_VM | CLONE_VFORK): a fork whose child starts on stack
 * (its own copy of the memory: copy-on-write, not shared), and the parent
 * waits in proc_vfork_wait until the child runs exec or ends
 */
int proc_fork_vfork(struct regs *r, uint64_t stack) {
    uint64_t sp = r->rsp;
    r->rsp = stack;
    int pid = fork_common(r, 1);
    r->rsp = sp;
    return pid;
}

void proc_vfork_wait(int pid) {
    process_t *me = get_cur_proc();
    while(!proc_interrupted(me)) {
        process_t *c = proc_get(pid);
        int done = c == NULL || c->state == PROC_STOPPED || !c->vfork_pending;
        proc_put(c);
        if(done)
            break;
        // exec and exit wake child_wq; the timeout covers a wake between the check and the sleep
        uint64_t f = irq_save();
        waitq_reason("vfork");
        waitq_sleep_ns(&me->child_wq, 20 * NSEC_PER_MSEC);
        irq_restore(f);
    }
}

/**
 * exec: replaces the program of the current process with the executable path
 * (absolute). args[0..n-1] (lens: their lengths) become argv, env (strings one
 * after the other, an empty one at the end) the environment; they must be in
 * kernel memory, the old address space goes away. The process keeps its pid,
 * parent, process group, directory, open files, blocked and pending signals and
 * the alarm; caught signals go back to SIG_DFL (ignored ones stay ignored).
 * r is the frame of the system call: on success it starts the new program
 * (its _start reads argc, argv, envp and auxv from the stack) and 0 is returned. On error the old
 * program goes on and -errno is returned
 */
int proc_exec(struct regs *r, char *path, char **args, int *lens, int n, char *env) {
    process_t *me = get_cur_proc();
    if(me == NULL || proc_is_kernel(me))
        return -EPERM;
    // The other threads end first (like Linux); the caller becomes the main thread
    int err = exec_single_thread(me);
    if(err)
        return err;
    thread_t *t = me->thread_list;
    
    uint64_t file_size = 0;
    pc_key_t key;
    uint8_t *image = load_elf_file(path, &file_size, &key);
    if(image == NULL)
        return -ENOENT;
    if(!elf_validate((elf_header_t *) image, file_size)) {
        free_elf_file(image, file_size);
        return -ENOEXEC;
    }
    // The dynamic linker and the cached pages now: nothing may sleep with preemption off
    elf_prep_t *prep;
    int ierr = elf_prepare(image, file_size, &key, path, &prep);
    if(ierr < 0) {
        free_elf_file(image, file_size);
        return ierr;
    }
    page_dir_t *pdir = create_address_space();
    if(pdir == NULL) {
        free_elf_file(image, file_size);
        elf_prepare_put(prep);
        return -ENOMEM;
    }
    
    // The new layout is built in a scratch thread and copied once it is complete
    thread_t nt;
    proc_image_t nm;
    memset(&nt, 0, sizeof(nt));
    memset(&nm, 0, sizeof(nm));
    
    // With preemption off: the scheduler would put back the old address space
    preempt_disable();
    page_dir_t *old = get_page_directory();
    change_page_directory(pdir);
    if((err = load_elf_relocate(&nt, &nm, pdir, image, file_size, prep)) < 0)
        ;
    else if(!build_stack_heap(&nt, &nm, pdir))
        err = -ENOMEM;
    else if(!stack_fill(&nt, &nm, image, file_size, path, args, lens, n, env))
        err = -E2BIG;
    if(err) {
        change_page_directory(old);
        preempt_enable();
        free_elf_file(image, file_size);
        elf_prepare_put(prep);
        delete_address_space(pdir);
        return err;
    }
    
    // Point of no return: the process runs the new program from here
    vm_area_t *maps = mmap_detach(me);
    uint64_t flags = sched_lock_irqsave();
    me->pdir = pdir;
    t->eip = nt.eip;
    t->esp = nt.esp;
    t->stack_limit = nt.stack_limit;
    t->stack_low = nt.stack_low;
    me->mem = nm;
    t->clear_tid = 0;
    if(me->vfork_pending) {
        // The parent of a vfork goes on now (it sleeps on its child_wq)
        me->vfork_pending = 0;
        process_t *parent = get_proc_by_id(me->parent_pid);
        if(parent)
            waitq_wake(&parent->child_wq);
    }
    // Name: the file name without the directories
    char *base = path;
    for(char *c = path; *c; c++)
        if(*c == '/')
            base = c + 1;
    memset(me->name, 0, sizeof(me->name));
    strncpy(me->name, base, sizeof(me->name) - 1);
    // The handlers were in the old program
    for(int i = 0; i < KSIG_NSIG; i++) {
        if(me->sig_handler[i] != (uint64_t) SIG_IGN)
            me->sig_handler[i] = (uint64_t) SIG_DFL;
        me->sig_restorer[i] = 0;
        me->sig_flags[i] = 0;
        me->sig_act_mask[i] = 0;
    }
    sched_unlock_irqrestore(flags);
    // A clean FPU/SSE/AVX state, like a new program
    fpu_copy_initial(t->fpu);
    fpu_restore(t->fpu);
    // No TLS yet: the C library of the new program sets it (arch_prctl)
    t->fs_base = 0;
    msr_write(MSR_FS_BASE, 0);
    t->alt_sp = t->alt_size = 0;    // no sigaltstack in the new program
    preempt_enable();
    
    free_elf_file(image, file_size);
    elf_prepare_put(prep);
    // The old mappings: shared files get their written pages back, files close
    mmap_release(maps, old);
    // Nothing uses the old address space any more (one thread per program);
    // pages shared copy-on-write with a parent or a child lose one owner
    delete_address_space(old);
    // Handles never reach the new program (passed only explicitly)
    handle_table_release(me, 0);
    task_exec(me);
    // Descriptors marked FD_CLOEXEC don't reach the new program
    for(int i = 0; i < PROC_MAX_FILES; i++) {
        vfile_t *f = NULL;
        flags = spin_lock_irqsave(&me->fd_lock);
        if(me->fd_flags[i] & FD_CLOEXEC) {
            f = me->files[i];
            me->files[i] = NULL;
        }
        me->fd_flags[i] = 0;
        spin_unlock_irqrestore(&me->fd_lock, flags);
        if(f)
            vfs_close(f);
    }
    
    // The system call "returns" to the entry point of the new program
    uint64_t vector = r->int_no;
    memset(r, 0, sizeof(struct regs));
    r->int_no = vector;
    r->rip = nt.eip;
    r->rsp = nt.esp;
    r->rflags = 0x202;
    r->cs = GDT_USER_CODE | 3;
    r->ss = GDT_USER_DATA | 3;
    return 0;
}

/**
 * The kernel's pid 1 becomes the user program init (Linux kernel_execve): path
 * (absolute) with args[0..n-1] (lens: their lengths) and env (strings one after
 * the other, an empty one at the end), all in kernel memory. stdin, stdout and
 * stderr are /dev/console, opened while pid 1 is still a kernel process, so the
 * console doesn't become its controlling terminal. pid 1 leads session 1 and
 * process group 1. Returns -errno if the program can't be loaded (pid 1 stays
 * in the kernel and can try another one); on success it never returns
 */
int proc_exec_init(char *path, char **args, int *lens, int n, char *env) {
    process_t *me = get_cur_proc();
    if(me == NULL || !proc_is_kernel(me) || me->thread_list->pid != INIT_PID)
        return -EPERM;
    thread_t *t = me->thread_list;

    uint64_t file_size = 0;
    pc_key_t key;
    uint8_t *image = load_elf_file(path, &file_size, &key);
    if(image == NULL)
        return -ENOENT;
    if(!elf_validate((elf_header_t *) image, file_size)) {
        free_elf_file(image, file_size);
        return -ENOEXEC;
    }
    // The dynamic linker and the cached pages now: nothing may sleep with preemption off
    elf_prep_t *prep;
    int ierr = elf_prepare(image, file_size, &key, path, &prep);
    if(ierr < 0) {
        free_elf_file(image, file_size);
        return ierr;
    }
    page_dir_t *pdir = create_address_space();
    if(pdir == NULL) {
        free_elf_file(image, file_size);
        elf_prepare_put(prep);
        return -ENOMEM;
    }
    // The console may sleep in open: before preemption goes off
    vfile_t *console = vfs_open("/dev/console", "r+", NULL);

    thread_t nt;
    proc_image_t nm;
    memset(&nt, 0, sizeof(nt));
    memset(&nm, 0, sizeof(nm));
    preempt_disable();
    page_dir_t *old = get_page_directory();
    change_page_directory(pdir);
    int err = 0;
    if((err = load_elf_relocate(&nt, &nm, pdir, image, file_size, prep)) < 0)
        ;
    else if(!build_stack_heap(&nt, &nm, pdir))
        err = -ENOMEM;
    else if(!stack_fill(&nt, &nm, image, file_size, path, args, lens, n, env))
        err = -E2BIG;
    if(err) {
        change_page_directory(old);
        preempt_enable();
        free_elf_file(image, file_size);
        elf_prepare_put(prep);
        delete_address_space(pdir);
        if(console)
            vfs_close(console);
        return err;
    }
    free_elf_file(image, file_size);
    elf_prepare_put(prep);

    // Point of no return. The new address space stays active: pid 1 is a
    // program from now on (the scheduler switches to me->pdir)
    uint64_t flags = sched_lock_irqsave();
    me->pdir = pdir;
    t->eip = nt.eip;
    t->esp = nt.esp;
    t->stack_limit = nt.stack_limit;
    t->stack_low = nt.stack_low;
    me->mem = nm;
    char *base = path;
    for(char *c = path; *c; c++)
        if(*c == '/')
            base = c + 1;
    memset(me->name, 0, sizeof(me->name));
    strncpy(me->name, base, sizeof(me->name) - 1);
    strcpy(me->cwd, "/");
    me->pgid = me->sid = INIT_PID;
    me->parent_pid = 0;
    for(int i = 0; i < PROC_STDIO; i++) {
        me->files[i] = (console && i > 0) ? vfs_dup(console) : (i == 0 ? console : NULL);
        me->fd_flags[i] = 0;
    }
    for(int i = 0; i < KSIG_NSIG; i++) {
        me->sig_handler[i] = (uint64_t) SIG_DFL;
        me->sig_restorer[i] = 0;
        me->sig_flags[i] = 0;
        me->sig_act_mask[i] = 0;
    }
    get_cur_thread()->sig_mask = 0;
    get_cur_thread()->sig_pending = 0;
    me->sig_pending = 0;
    sched_unlock_irqrestore(flags);
    fpu_copy_initial(t->fpu);
    fpu_restore(t->fpu);
    // No TLS yet: the C library of the new program sets it (arch_prctl)
    t->fs_base = 0;
    msr_write(MSR_FS_BASE, 0);

    // Into user mode through the interrupt return path (it does swapgs). The
    // frame is on this kernel stack, which the program's interrupts reuse from
    // the top (rsp0): nothing below it is needed any more
    struct regs r;
    memset(&r, 0, sizeof(r));
    r.rip = nt.eip;
    r.rsp = nt.esp;
    r.rflags = 0x202;
    r.cs = GDT_USER_CODE | 3;
    r.ss = GDT_USER_DATA | 3;
    disable_int();
    preempt_enable();
    isr_enter_frame((uint64_t) &r);
    return 0;   // not reached
}

/*
 * The end of threads and processes. A process ends when its last live thread
 * does: exit (one thread), exit_group / a deadly signal / kill (killed: every
 * thread stops at its next safe point: the end of a system call, or, when
 * the scheduler picks it interrupted in user mode, in the kernel right away
 * (proc_exit_redirect), so every thread ends in its own context and none
 * holding a kernel lock). The last thread gives back what others can see
 * (exit_release: handles, files, mappings) before the process stops; only its
 * memory stays until it is removed (waitpid, the reaper). A thread that ends
 * stays in its process (state PROC_STOPPED)
 * until proc_reap_threads frees it once no CPU runs it; the main thread stays
 * until the process is removed.
 */

// The code the parent gets (sched_lock held)
static int exit_status(process_t *p, int code) {
    if(p->group_exit)
        return p->exit_code;
    if(p->killed)
        return EXIT_SIGNALED(p->kill_sig ? p->kill_sig : SIGKILL);
    return code;
}

/**
 * Thread t has stopped (state PROC_STOPPED set by the caller). If it was the
 * last one, the process stops: 1 (the caller notifies). sched_lock held
 */
static int thread_gone_locked(process_t *p, thread_t *t, int code) {
    p->live_threads--;
    if(p->live_threads > 0) {
        task_exited_locked(p, t);       // its handles see TERMINATED
        return 0;
    }
    p->exit_code = exit_status(p, code);
    p->state = PROC_STOPPED;
    task_exited_locked(p, t);
    proc_exit_notify(p);
    return 1;
}

int proc_wait_status(int code) {
    if(code <= EXIT_SIGNALED(1) && code > EXIT_SIGNALED(KSIG_NSIG))
        return EXIT_SIGNALED(0) - code;         // killed: the signal in bits 0-6
    return (code & 0xFF) << 8;
}

// CLONE_CHILD_CLEARTID: *clear_tid = 0 and one futex waiter wakes (pthread_join)
static void clear_child_tid(process_t *p, thread_t *t) {
    uint64_t a = t->clear_tid;
    t->clear_tid = 0;
    if(a == 0 || (a & 3) || !vmm_user_ok(p->pdir, a, sizeof(uint32_t), 1))
        return;
    __atomic_store_n((uint32_t *) a, 0, __ATOMIC_SEQ_CST);
    futex_op(a, FUTEX_WAKE, 1, 0, 0, 0);
}

/**
 * The current thread ends with code (its own context: system call or exception).
 * Its process ends with it if it was the last live thread. Never returns
 */
void proc_thread_exit(int code) {
    process_t *cur = get_cur_proc();
    thread_t *t = get_cur_thread();
    if(cur == NULL || t == NULL) {
        printk(KERN_INFO "Process not found\n");
        enable_int();
        while(1)
            halt();
    }
    if(!cur->killed)
        clear_child_tid(cur, t);
    uint64_t f = sched_lock_irqsave();
    int last = cur->live_threads == 1;
    if(last && cur->thread_list->pid == INIT_PID) {
        sched_unlock_irqrestore(f);
        // Like Linux: the system can't go on without init (it adopts the orphans)
        panic("init ended (exit code %d, signal %d): attempted to kill init",
              code, cur->killed ? cur->kill_sig : 0);
    }
    if(!last) {
        t->state = PROC_STOPPED;
        thread_gone_locked(cur, t, code);
        sched_unlock_irqrestore(f);
        // Switch away: a stopped thread is never run again
        while(1)
            sched_yield();
    }
    sched_unlock_irqrestore(f);
    // The last thread. A session leader gives up its terminal (its foreground
    // group gets SIGHUP). Before the scheduler lock: the terminal lock is never
    // taken under it
    tty_session_end(cur);
    exit_release(cur);
    f = sched_lock_irqsave();
    t->state = PROC_STOPPED;
    if(cur->live_threads == 1 && thread_gone_locked(cur, t, code)) {
        // The parent (a program) may want to know (SIGCHLD is ignored if not caught)
        proc_signal(get_proc_by_id(cur->parent_pid), SIGCHLD);
    } else if(cur->live_threads > 1) {
        // A thread was created meanwhile: only this one ends
        thread_gone_locked(cur, t, code);
    }
    sched_unlock_irqrestore(f);
    while(1)
        sched_yield();
}

/**
 * exit_group: the process ends with ret, every thread of it. Never returns
 */
void end_proc(int ret) {
    process_t *cur = get_cur_proc();
    if(cur && cur->thread_list->pid == INIT_PID)
        panic("init ended (exit code %d, signal %d): attempted to kill init",
              ret, cur->killed ? cur->kill_sig : 0);
    if(cur) {
        uint64_t f = sched_lock_irqsave();
        if(!cur->killed) {
            cur->exit_code = ret;
            cur->group_exit = 1;
            cur->killed = 1;
        }
        sched_unlock_irqrestore(f);
        proc_wake_threads(cur);     // the others stop at their safe points
    }
    proc_thread_exit(ret);
}

// Where a killed thread interrupted in user mode goes (proc_exit_redirect)
static void exit_killed() {
    proc_thread_exit(0);    // the code: killed or group_exit decide it
}

void proc_exit_redirect(thread_t *t) {
    struct regs *r = (struct regs *) t->esp_kernel;
    // Its stack starts below the interrupt frame, rsp = 8 mod 16 as after a
    // call. Nothing is written there now: t may be the thread this CPU runs
    // schedule() for, on that very stack (the return address of isr_dispatch
    // is in that slot); exit never returns, so the slot is never read
    uint64_t sp = (((uint64_t) r) & ~0xFULL) - 8;
    r->rip = (uint64_t) exit_killed;
    r->cs = GDT_KERNEL_CODE;
    r->ss = GDT_KERNEL_DATA;
    r->rsp = sp;
    r->rflags = 0x202;      // interrupts on, like in a system call
    r->rbp = 0;             // the end of a backtrace
}

/**
 * Frees the exited threads of p (not the main one) that no CPU runs: called by
 * the process's own threads (clone, exec), so p can't go away meanwhile
 */
void proc_reap_threads(process_t *p) {
    while(1) {
        thread_t *dead = NULL;
        uint64_t f = sched_lock_irqsave();
        thread_t *t = p->thread_list->next;
        for(int i = 1; i < p->threads; i++, t = t->next) {
            if(t->state == PROC_STOPPED && t->on_cpu < 0) {
                dead = t;
                sched_remove_thread(t);
                break;
            }
        }
        sched_unlock_irqrestore(f);
        if(dead == NULL)
            return;
        free_thread(dead);
    }
}

/**
 * exec in a process with several threads: the others exit first (they get to a
 * safe point like with a kill); the caller becomes the main thread (the pid
 * stays). 0, or -errno if the process is being killed or another exec runs
 */
static int exec_single_thread(process_t *p) {
    thread_t *t = get_cur_thread();
    uint64_t f = sched_lock_irqsave();
    if(p->live_threads == 1 && p->threads == 1) {
        sched_unlock_irqrestore(f);
        return 0;
    }
    if(p->killed || (p->exec_thread && p->exec_thread != t)) {
        sched_unlock_irqrestore(f);
        return -EINTR;      // this thread ends at the end of the call
    }
    p->exec_thread = t;
    sched_unlock_irqrestore(f);
    proc_wake_threads(p);
    while(1) {
        f = sched_lock_irqsave();
        int alone = p->live_threads == 1;
        sched_unlock_irqrestore(f);
        if(alone || p->killed)
            break;
        sleep_ms(1);
    }
    // The others are gone: free them once off their CPUs
    while(1) {
        proc_reap_threads(p);
        f = sched_lock_irqsave();
        int others = p->threads - 1;
        thread_t *m = p->thread_list;
        if(others == 1 && m != t && m->state == PROC_STOPPED && m->on_cpu < 0) {
            // The main thread exited: this one takes its place and its id
            sched_take_main(t);
            m->state = PROC_STOPPED;
            others = 0;
        }
        p->exec_thread = others ? t : NULL;
        int killed = p->killed;
        sched_unlock_irqrestore(f);
        if(others == 0) {
            proc_reap_threads(p);
            return 0;
        }
        if(killed) {
            f = sched_lock_irqsave();
            p->exec_thread = NULL;
            sched_unlock_irqrestore(f);
            return -EINTR;
        }
        sleep_ms(1);
    }
}

/*
 * The kernel thread "reaper": frees the processes started by h_process_spawn
 * that ended with no handle left to them (proc_autoreap). Everything others
 * can see (files, handles, mappings) a process gives back itself when it ends
 * (exit_release); only its memory waits: a thread can't free the kernel stack
 * and page tables it runs on, so another thread does, like Linux frees a dead
 * task's stack after the switch away from it
 */
static waitq_t reaper_wq = WAITQ_INIT;

static void reaper_main() {
    while(1) {
        uint32_t seq = waitq_seq(&reaper_wq);
        proc_autoreap();
        uint64_t f = irq_save();
        waitq_reason("reaper");
        waitq_sleep_seq(&reaper_wq, seq, 0);
        irq_restore(f);
    }
}

void proc_reaper_start() {
    start_kernel_proc("reaper", &reaper_main);
}

void proc_exit_notify(process_t *p) {
    process_t *parent = get_proc_by_id(p->parent_pid);
    if(parent)
        waitq_wake(&parent->child_wq);
    // Nobody will wait for it: the reaper frees it
    if(task_reap_ready(p))
        waitq_wake(&reaper_wq);
}

/**
 * Removes a terminated process and frees all its memory
 */
void remove_proc(int pid) {
    process_t *cur = proc_get(pid);
    if(cur)
        proc_remove(cur);
}

void proc_remove(process_t *cur) {
    int pid = cur->thread_list->pid;
    if(__atomic_exchange_n(&cur->reaped, 1, __ATOMIC_ACQ_REL)) {
        proc_put(cur);      // another thread removes it
        return;
    }

    // Killed before it reached end_proc: its session ends here
    tty_session_end(cur);
    // Closing takes the lock of the filesystem (it may wait): before the scheduler stops.
    // The process has stopped: nothing else uses its files
    close_files(cur);
    
    // Another CPU may still be leaving it (end_proc): wait until no CPU runs it
    while(proc_on_cpu(cur))
        cpu_relax();
    uint64_t f = sched_lock_irqsave();
    sched_remove_proc(pid);
    // Its handle object no longer reaches it
    kobject_t *hobj = task_proc_detach(cur);
    // Its children (background programs of a shell) now belong to init
    process_t *p = sched_first();
    int orphan_zombie = 0;
    for(int i = 0; i < get_nproc(); i++, p = p->next) {
        if(p->parent_pid == pid) {
            p->parent_pid = INIT_PID;
            orphan_zombie |= p->state == PROC_STOPPED;
        }
    }
    if(orphan_zombie) {
        // A child that ended already: init reaps it (it waits for SIGCHLD)
        process_t *init = get_proc_by_id(INIT_PID);
        if(init) {
            waitq_wake(&init->child_wq);
            proc_signal(init, SIGCHLD);
        }
    }
    sched_unlock_irqrestore(f);
    kobj_put(hobj);
    // Out of the list: nobody finds it any more. Who still holds it (proc_get)
    // sees a stopped process; the process_t goes with the last proc_put
    release_resources(cur);
    proc_put(cur);      // ours
    proc_put(cur);      // the list's
}

/**
 * Creates a kernel process from a function
 */
int start_kernel_proc(char *name, void *addr) {
    return start_kernel_proc_ex(name, addr, -1);
}

/**
 * idle_cpu >= 0: the idle process of that CPU, marked before the scheduler
 * sees it (no other CPU may ever run it)
 */
int start_kernel_proc_ex(char *name, void *addr, int idle_cpu) {
    process_t *proc = (process_t *) kmalloc(sizeof(process_t));
    if(proc == NULL)
        return PROC_STOPPED;
    proc_init_struct(proc);
    strncpy(proc->name, name, sizeof(proc->name) - 1);
    proc->state = PROC_NEW;
    proc->pdir = NULL;      // kernel processes use the kernel address space
    proc->start_ticks = get_total_ticks();
    proc->thread_list = create_thread();
    if(proc->thread_list == NULL) {
        kfree(proc);
        return PROC_STOPPED;
    }
    thread_t *thread = proc->thread_list;
    thread->main = 1;
    thread->parent = (void *) proc;
    thread->eip = (uintptr_t) addr;
    // Kernel threads run on their kernel stack (8 bytes below the top, like after a call)
    thread->stack_limit = thread->stack_kernel_limit;
    thread->esp = thread->stack_kernel_limit - 8;
    thread->esp_kernel = build_thread_frame(thread, thread->eip, thread->esp, 0, 0, 0);
    
    proc->pdir = get_kern_directory();
    proc->threads = 1;
    thread->state = PROC_ACTIVE;
    proc->state = PROC_ACTIVE;
    proc->pgid = thread->pid;
    if(idle_cpu >= 0) {
        proc->idle = 1;
        thread->on_cpu = idle_cpu;
        thread->last_cpu = idle_cpu;
    }
    
    sched_add_proc(proc);
    return thread->pid;
}

/**
 * Returns given id process state
 */
int proc_state(int id) {
    process_t *cur = proc_get(id);
    if(cur == NULL)
        return PROC_STOPPED;
    int state = cur->state;
    proc_put(cur);
    return state;
}

/**
 * Console and kernel threads: they can't be killed
 */
int proc_is_kernel(process_t *proc) {
    return proc->pdir == get_kern_directory() || proc->pdir == NULL;
}

/**
 * Asks a program to stop (Ctrl+C, kill). It stops the next time it runs in user
 * mode (see schedule) or at the end of the system call it is executing, so that
 * it never stops while holding a kernel lock.
 * Returns 1 if the process exists and can be killed
 */
int kill_proc(int pid) {
    return proc_signal_pid(pid, SIGKILL);
}

/**
 * Called at the end of system calls: stops the current program if it was killed
 */
void proc_check_killed() {
    process_t *cur = get_cur_proc();
    thread_t *t = get_cur_thread();
    if(cur && t && !proc_is_kernel(cur) && thread_must_exit(t))
        proc_thread_exit(0);     // the exit code comes from kill_sig / exit_group
}
