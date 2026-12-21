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
 * System and process information (system calls sysinfo/proclist and /proc)
 */

#include <arch/x86_64/hal.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/thread.h>
#include <proc/mutex.h>
#include <proc/info.h>
#include <proc/handle.h>
#include <proc/waitq.h>
#include <arch/x86_64/clock.h>
#include <fs/tty.h>
#include <mm/memory.h>
#include <mm/mmap.h>
#include <shared/string.h>
#include <boot_info.h>
#include <drivers/video.h>

extern uint8_t kernel_start[];
extern uint8_t kernel_end[];

void sysinfo_fill(sysinfo_t *s) {
    memset(s, 0, sizeof(*s));
    boot_info_t *bi = get_boot_info();
    s->uptime_ms = get_total_ticks();
    s->idle_ms = get_idle_ticks();
    s->mem_installed_kb = (uint64_t) bi->mem_lower + bi->mem_upper;
    s->mem_total_kb = (uint64_t) get_max_blocks() * 4;
    s->mem_free_kb = (uint64_t) (get_max_blocks() - get_used_blocks()) * 4;
    s->mem_kernel_kb = KERNEL_SPACE_END / 1024;
    s->kernel_image_kb = (uint64_t) (kernel_end - kernel_start) / 1024;
    kheap_stats_t heap;
    kheap_stats(&heap);
    s->kernel_heap_kb = heap.total / 1024;
    s->kernel_heap_used_kb = heap.used / 1024;
    uint64_t fb;
    video_get_info(&s->screen_width, &s->screen_height, &s->screen_bpp, &fb);
    s->framebuffer_kb = fb / 1024;
    s->nproc = get_nproc();
    s->page_size = PAGE_SIZE;
    s->timer_hz = 1000;
}

/**
 * Fills o from p (interrupts disabled: the list changes when programs start and end)
 */
static void fill(process_t *p, procinfo_t *o) {
    memset(o, 0, sizeof(*o));
    thread_t *t = p->thread_list;
    o->pid = t->pid;
    o->state = p->state;
    o->kernel = proc_is_kernel(p);
    o->background = p->background;
    o->killed = p->killed;
    strncpy(o->name, p->name, sizeof(o->name) - 1);
    strncpy(o->cwd, p->cwd, sizeof(o->cwd) - 1);
    for(int f = 0; f < PROC_MAX_FILES; f++)
        if(p->files[f])
            o->open_files++;
    o->cpu_ms = p->cpu_ns / 1000000;
    o->start_ms = p->start_ticks;
    o->kernel_stack_kb = KERNEL_STACK_SIZE / 1024;
    o->ppid = p->parent_pid;
    o->foreground = tty_is_fg(p);   // lockless: called under the scheduler lock
    o->pgid = p->pgid;
    o->sid = p->sid;
    o->tty = tty_ctty_peek(p);
    o->threads = p->live_threads;
    thread_t *x = t;
    for(int i = 0; i < p->threads; i++, x = x->next)
        if(x->state != PROC_STOPPED && !x->blocked)
            o->active_threads++;
    o->handles = handle_count(p);
    o->user_ms = p->user_ns / 1000000;
    o->sys_ms = p->sys_ns / 1000000;
    o->sig_pending = p->sig_pending | t->sig_pending;
    o->sig_blocked = t->sig_mask;
    for(int s = 1; s < KSIG_NSIG; s++) {
        if(p->sig_handler[s] == 1)              // SIG_IGN
            o->sig_ignored |= 1ULL << (s - 1);
        else if(p->sig_handler[s] > 1)
            o->sig_caught |= 1ULL << (s - 1);
    }
    if(!o->kernel) {
        proc_image_t *m = &p->mem;
        o->image_kb = m->image_size / 1024;
        o->stack_kb = (t->stack_limit - t->stack_low) / 1024;
        o->heap_kb = (((m->heap_limit + PAGE_SIZE - 1) & ~(uint64_t) (PAGE_SIZE - 1)) - m->heap) / 1024;
        o->mapped_kb = mmap_resident_kb(p);     // order sched_lock -> mmap_lock
    }
}

int proc_info_list(procinfo_t *out, int max) {
    uint64_t flags = sched_lock_irqsave();
    process_t *p = get_cur_proc();
    int n = get_nproc();
    int count = 0;
    for(int i = 0; i < n && count < max; i++, p = p->next)
        fill(p, &out[count++]);
    sched_unlock_irqrestore(flags);
    return count;
}

int proc_info_get(int pid, procinfo_t *out) {
    uint64_t flags = sched_lock_irqsave();
    process_t *p = get_proc_by_id(pid);     // the id table, not a walk of the list
    int found = p && p->thread_list && p->thread_list->pid == pid;
    if(found)
        fill(p, out);
    sched_unlock_irqrestore(flags);
    return found;
}

// What a sleeping thread waits for: the reason its sleep was given (waitq_reason)
static const char *wait_name(thread_t *t, process_t *p) {
    const char *what = t->wait_what;
    if(what)
        return what;
    if(t->wait_on == &p->child_wq)
        return "waitpid";
    return (t->wait_on == NULL && t->wait_timeout) ? "sleep" : "wait";
}

int proc_thread_info(int pid, thread_info_t *out, int max) {
    uint64_t flags = sched_lock_irqsave();
    process_t *p = get_proc_by_id(pid);
    if(p == NULL || p->thread_list == NULL || p->thread_list->pid != pid) {
        sched_unlock_irqrestore(flags);
        return -1;
    }
    uint64_t now = clock_ns();
    int n = 0;
    thread_t *t = p->thread_list;
    for(int i = 0; i < p->threads && n < max; i++, t = t->next) {
        thread_info_t *o = &out[n++];
        memset(o, 0, sizeof(*o));
        o->tid = t->pid;
        int on_cpu = t->on_cpu;
        o->cpu = on_cpu >= 0 ? on_cpu : t->last_cpu;
        o->wait = "-";
        o->timeout_ms = -1;
        if(t->state == PROC_STOPPED) {
            o->state = THREAD_INFO_EXITED;
        } else if(t->blocked) {
            o->state = THREAD_INFO_SLEEPING;
            o->wait = wait_name(t, p);
            if(t->wait_timeout)
                o->timeout_ms = t->wake_at > now ? (int64_t) ((t->wake_at - now) / 1000000) : 0;
        } else if(on_cpu >= 0 && !t->on_rq) {
            o->state = THREAD_INFO_RUNNING;
        } else {
            o->state = THREAD_INFO_READY;
        }
        o->cpu_ms = t->cpu_ns / 1000000;
        o->user_ms = t->user_ns / 1000000;
        o->sys_ms = t->sys_ns / 1000000;
        o->nvcsw = t->nvcsw;
        o->nivcsw = t->nivcsw;
        o->start_ms = t->start_ticks;
        if(!proc_is_kernel(p) && t->stack_limit > t->stack_low)
            o->stack_kb = (t->stack_limit - t->stack_low) / 1024;
        o->sig_pending = t->sig_pending;
        o->sig_blocked = t->sig_mask;
        o->affinity = t->affinity.bits[0];
        o->tls = t->fs_base;
    }
    sched_unlock_irqrestore(flags);
    return n;
}
