#include "diag.h"

/*
 * What processes use: their time, and what grows (leaks); how long the kernel takes
 */

/* ---- Time ---- */

static uint64_t sleep_sum(const mx_thread_times_record_t *t) {
    uint64_t sum = 0;
    for(int i = 0; i < MX_WAIT_CLASSES; i++)
        sum += t->sleep_ns[i];
    return sum;
}

static void add_times(mx_thread_times_record_t *sum, const mx_thread_times_record_t *t) {
    sum->user_ns += t->user_ns;
    sum->sys_ns += t->sys_ns;
    sum->ready_ns += t->ready_ns;
    if(t->longest_ready_ns > sum->longest_ready_ns)
        sum->longest_ready_ns = t->longest_ready_ns;
    for(int i = 0; i < MX_WAIT_CLASSES; i++)
        sum->sleep_ns[i] += t->sleep_ns[i];
}

static void print_times(int id, const char *name, const mx_thread_times_record_t *t) {
    static const int order[] = {MX_WAIT_LOCK, MX_WAIT_DISK, MX_WAIT_MESSAGE, MX_WAIT_NETWORK, MX_WAIT_INPUT,
                                MX_WAIT_TIME, MX_WAIT_CHILD, MX_WAIT_OTHER};
    uint64_t all = t->user_ns + t->sys_ns + t->ready_ns + sleep_sum(t);
    char longest[16], life[16];
    fmt_ns(longest, sizeof(longest), t->longest_ready_ns);
    fmt_ns(life, sizeof(life), all);
    uint64_t parts[3 + MX_WAIT_CLASSES] = {t->user_ns, t->sys_ns, t->ready_ns};
    for(int i = 0; i < MX_WAIT_CLASSES; i++)
        parts[3 + i] = t->sleep_ns[order[i]];
    printf("%5d %-14.14s %7s ", id, name, life);
    for(int i = 0; i < 3 + MX_WAIT_CLASSES; i++) {
        uint64_t p = all ? parts[i] * 1000 / all : 0;
        if(parts[i] == 0)
            printf("      -");
        else
            printf("  %3lu.%lu", UL(p / 10), UL(p % 10));
    }
    printf("  %8s\n", longest);
}

int show_time(int n, char **args) {
    int pid = n ? atoi(args[0]) : 0;
    uint32_t np;
    mx_process_record_t *procs = need_list(MX_INFO_PROCESSES, &np);
    int found = 0;
    printf("Percent of the time since the start (all threads added up): running in the program and in the\n"
           "kernel, READY for a CPU that was busy, asleep. LONGEST: the longest wait for a CPU\n\n"
           "%5s NAME              TIME     USER KERNEL  READY   LOCK   DISK MESSAG    NET  INPUT   TIME  CHILD  OTHER"
           "   LONGEST\n", pid ? "  TID" : "  PID");
    for(uint32_t i = 0; i < np; i++) {
        mx_handle_t h;
        uint32_t nt = 0;
        if((procs[i].flags & MX_PROCESS_KERNEL) && strncmp(procs[i].name, "idle", 4) == 0)
            continue;               // (it runs when there is nothing else)
        if((pid && procs[i].pid != pid) || mx_process_open(system_handle(), procs[i].pid, &h) != MX_OK)
            continue;
        mx_thread_times_record_t *t = h_query_list(h, MX_INFO_PROCESS_TIMES, &nt), sum;
        mx_handle_close(h);
        if(t == NULL)
            continue;
        found = 1;
        memset(&sum, 0, sizeof(sum));
        for(uint32_t k = 0; k < nt; k++) {
            add_times(&sum, &t[k]);
            if(pid && (t[k].tid || sleep_sum(&t[k])))
                print_times(t[k].tid, t[k].tid ? procs[i].name : "(ended)", &t[k]);
        }
        if(!pid)
            print_times(procs[i].pid, procs[i].name, &sum);
        free(t);
    }
    free(procs);
    if(!found)
        fprintf(stderr, "diag: no such process\n");
    return !found;
}

/* ---- Leaks ---- */

typedef struct {
    mx_memory_info_t memory;
    mx_process_record_t *procs;
    mx_object_record_t *objects;
    uint32_t nprocs, nobjects;
} snapshot_t;

static void take(snapshot_t *s) {
    need_info(MX_INFO_MEMORY, &s->memory);
    s->procs = need_list(MX_INFO_PROCESSES, &s->nprocs);
    s->objects = need_list(MX_INFO_OBJECTS, &s->nobjects);
}

static void grown(const char *what, uint64_t was, uint64_t is) {
    if(was != is)
        printf("  %-28s %8lu -> %-8lu %+ld\n", what, UL(was), UL(is), (long) (is - was));
}

// How many objects of each type made after the koid last are held by a process, or by nobody
static void new_objects(const snapshot_t *now, uint64_t last) {
    uint32_t nh, total = 0;
    holder_t *holders = load_holders(now->procs, now->nprocs, &nh);
    for(uint32_t i = 0; i <= nh; i++) {
        uint32_t count[MX_OBJ_TYPE_COUNT] = {0}, sum = 0;
        for(uint32_t k = 0; k < now->nobjects; k++) {
            const mx_object_record_t *o = &now->objects[k];
            int held = i == nh && o->handle_count == 0 && o->type != MX_OBJ_TYPE_FD && o->type != MX_OBJ_TYPE_ASPACE;
            for(uint32_t j = 0; i < nh && j < holders[i].n && !held; j++)
                held = holders[i].h[j].koid == o->koid;
            if(o->koid <= last || !held || o->type >= MX_OBJ_TYPE_COUNT || holders[i].pid == getpid())
                continue;
            count[o->type]++;
            sum++;
        }
        if(sum == 0)
            continue;
        const char *name = "";
        for(uint32_t k = 0; i < nh && k < now->nprocs; k++)
            if(now->procs[k].pid == holders[i].pid)
                name = now->procs[k].name;
        if(total == 0)
            printf("\nObjects made meanwhile that are still there, by who holds them:\n");
        total += sum;
        if(i < nh)
            printf("  %5d %-14s", holders[i].pid, name);
        else
            printf("  %-20s", "the kernel");
        for(uint32_t t = 0; t < MX_OBJ_TYPE_COUNT; t++)
            if(count[t])
                printf(" %s %u", mx_obj_type_name(t), count[t]);
        printf("\n");
    }
    free_holders(holders, nh);
    if(total == 0)
        printf("\nNo object made meanwhile is still held.\n");
}

int show_leaks(int n, char **args) {
    int seconds = n ? atoi(args[0]) : 10;
    if(seconds < 1)
        seconds = 1;
    snapshot_t a, b;
    take(&a);
    uint64_t last = 0;
    for(uint32_t i = 0; i < a.nobjects; i++)
        if(a.objects[i].koid > last)
            last = a.objects[i].koid;
    sleep_ms(seconds * 1000L);
    take(&b);
    printf("In %d seconds:\n", seconds);
    grown("free memory, KB", a.memory.free_kb, b.memory.free_kb);
    grown("files in memory, KB", a.memory.page_cache_kb, b.memory.page_cache_kb);
    grown("kernel heap in use, KB", a.memory.kernel_heap_used_kb, b.memory.kernel_heap_used_kb);
    grown("kernel objects", a.nobjects, b.nobjects);
    int any = 0;
    for(uint32_t i = 0; i < b.nprocs; i++) {
        const mx_process_record_t *q = &b.procs[i], *p = NULL;
        for(uint32_t k = 0; k < a.nprocs; k++)
            if(a.procs[k].pid == q->pid)
                p = &a.procs[k];
        if(p == NULL || q->pid == getpid())
            continue;
        long memory = (long) (q->heap_kb + q->mapped_kb + q->stack_kb) - (long) (p->heap_kb + p->mapped_kb + p->stack_kb);
        int handles = (int) (q->handles - p->handles), files = (int) (q->files - p->files);
        int threads = (int) (q->threads - p->threads);
        if(memory <= 0 && handles <= 0 && files <= 0 && threads <= 0)
            continue;
        if(!any++)
            printf("\nProcesses that have more now:\n  PID   NAME           MEMORY KB  HANDLES    FILES  THREADS\n");
        printf("  %5d %-14s %+9ld %+8d %+8d %+8d\n", q->pid, q->name, memory, handles, files, threads);
    }
    new_objects(&b, last);
    free(a.procs);
    free(a.objects);
    free(b.procs);
    free(b.objects);
    return 0;
}

/* ---- Latencies ---- */

// The time that part/1000 of the events didn't reach: the end of the bucket it falls in
static uint64_t percentile(const mx_latency_record_t *l, uint64_t part) {
    uint64_t want = (l->count * part + 999) / 1000, seen = 0;
    for(int i = 0; i < MX_LATENCY_BUCKETS; i++) {
        seen += l->bucket[i];
        if(seen >= want)
            return (2ULL << i) < l->worst_ns ? 2ULL << i : l->worst_ns;
    }
    return l->worst_ns;
}

static void worst_text(const mx_latency_record_t *l, char *out, int len) {
    uint32_t n;
    const char *name = "ended";
    if(l->kind == MX_LATENCY_DISK_READ || l->kind == MX_LATENCY_DISK_WRITE) {
        snprintf(out, len, "sector %lu", UL(l->worst_what));
    } else if(l->kind == MX_LATENCY_INTERRUPT) {
        mx_interrupt_record_t *v = need_list(MX_INFO_INTERRUPTS, &n);
        for(uint32_t i = 0; i < n; i++)
            if(v[i].vector == l->worst_what)
                name = v[i].name;
        snprintf(out, len, "%s", name);
        free(v);
    } else {
        mx_wait_record_t *w = need_list(MX_INFO_WAITS, &n);
        for(uint32_t i = 0; i < n; i++)
            if(w[i].tid == l->worst_tid)
                name = w[i].name;
        snprintf(out, len, "thread %d (%s)", l->worst_tid, name);
        free(w);
    }
}

int show_latency(int n, char **args) {
    static const char *const kinds[] = {"wake-up to run", "interrupt", "read", "write"};
    (void) n;
    (void) args;
    uint32_t count;
    mx_latency_record_t *list = need_list(MX_INFO_LATENCY, &count);
    printf("LATENCY              COUNT     MEAN  50%% UNDER  99%% UNDER  99.9%%      WORST\n");
    for(uint32_t i = 0; i < count; i++) {
        const mx_latency_record_t *l = &list[i];
        if(l->count == 0 || l->kind >= sizeof(kinds) / sizeof(kinds[0]))
            continue;
        char name[32], mean[16], half[16], most[16], nearly[16], worst[16], at[24], what[48];
        snprintf(name, sizeof(name), "%s%s%s", l->name, l->name[0] ? " " : "", kinds[l->kind]);
        fmt_ns(mean, sizeof(mean), l->total_ns / l->count);
        fmt_ns(half, sizeof(half), percentile(l, 500));
        fmt_ns(most, sizeof(most), percentile(l, 990));
        fmt_ns(nearly, sizeof(nearly), percentile(l, 999));
        fmt_ns(worst, sizeof(worst), l->worst_ns);
        fmt_duration(at, sizeof(at), l->worst_at_ms);
        worst_text(l, what, sizeof(what));
        printf("%-15s %10lu %8s %10s %10s %8s  %8s: %s, %s after the start\n", name, UL(l->count), mean, half, most, nearly,
               worst, what, at);
    }
    free(list);
    return 0;
}
