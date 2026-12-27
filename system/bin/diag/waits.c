#include "diag.h"

/*
 * Who waits for whom. The kernel gives every sleeping thread with what it waits for; the
 * handles of the processes say who can make that happen. A thread is alive if it runs or
 * something outside may wake it (a device, the time, the network, a file), or if one of
 * those that can wake it is alive. The others block each other for ever: a deadlock.
 *
 * What isn't known counts as alive, so a thread is never called stuck by mistake: a
 * handle on its way in a message, a process the caller may not look at, a pipe.
 */

typedef struct {
    mx_process_record_t *procs;
    mx_wait_record_t *waits;
    mx_wait_object_record_t *objects;
    holder_t *holders;
    uint32_t nprocs, nwaits, nobjects, nholders;
    uint8_t *alive;             // of waits
} graph_t;

static void load(graph_t *g) {
    // The threads first: one that slept then and has no waker now would be a mistake the
    // second look finds (count_stuck)
    g->waits = need_list(MX_INFO_WAITS, &g->nwaits);
    g->objects = need_list(MX_INFO_WAIT_OBJECTS, &g->nobjects);
    g->procs = need_list(MX_INFO_PROCESSES, &g->nprocs);
    g->holders = load_holders(g->procs, g->nprocs, &g->nholders);
    g->alive = calloc(g->nwaits + 1, 1);
    if(g->alive == NULL)
        out_of_memory();
}

static void unload(graph_t *g) {
    free(g->waits);
    free(g->objects);
    free(g->procs);
    free_holders(g->holders, g->nholders);
    free(g->alive);
}

static int is(const mx_wait_record_t *w, const char *what) {
    return strcmp(w->what, what) == 0;
}

static const mx_process_record_t *process(const graph_t *g, int32_t pid) {
    for(uint32_t i = 0; i < g->nprocs; i++)
        if(g->procs[i].pid == pid)
            return &g->procs[i];
    return NULL;
}

// A thread of pid other than tid is alive: one that doesn't sleep, or sleeps and will wake
static int process_alive(const graph_t *g, int32_t pid, int32_t but_tid) {
    const mx_process_record_t *p = process(g, pid);
    uint32_t asleep = 0;
    for(uint32_t i = 0; i < g->nwaits; i++) {
        if(g->waits[i].pid != pid)
            continue;
        asleep++;
        if(g->alive[i] && g->waits[i].tid != but_tid)
            return 1;
    }
    return p == NULL || asleep < p->threads;
}

/* ---- Who can wake a thread: a list of pids (a tid for a mutex) ---- */

#define MAX_WAKERS  64

typedef struct {
    int32_t id[MAX_WAKERS];
    int n;
    int outside;                // or something that isn't a thread, or isn't known
} wakers_t;

static void add_waker(wakers_t *w, int32_t id) {
    for(int i = 0; i < w->n; i++)
        if(w->id[i] == id)
            return;
    if(w->n < MAX_WAKERS)
        w->id[w->n++] = id;
    else
        w->outside = 1;
}

// The processes with a handle to koid: how many handles, and the record of one
static uint32_t find_holders(const graph_t *g, uint64_t koid, wakers_t *w, const mx_handle_record_t **one) {
    uint32_t found = 0;
    for(uint32_t i = 0; i < g->nholders; i++)
        for(uint32_t k = 0; k < g->holders[i].n; k++) {
            const mx_handle_record_t *h = &g->holders[i].h[k];
            if(h->koid != koid)
                continue;
            found++;
            if(one)
                *one = h;
            if(w)
                add_waker(w, g->holders[i].pid);
        }
    return found;
}

static void object_wakers(const graph_t *g, const mx_wait_object_record_t *o, wakers_t *w) {
    const mx_handle_record_t *h = NULL, *peer = NULL;
    int pid;
    uint32_t found = find_holders(g, o->koid, NULL, &h);
    if(h == NULL) {
        w->outside = 1;
        return;
    }
    switch(o->type) {
        case MX_OBJ_TYPE_CHANNEL:
            // (no holder of the other end: the kernel, or it is in a message)
            found = h->peer_koid ? find_holders(g, h->peer_koid, w, &peer) : 0;
            w->outside |= peer == NULL || found < peer->handle_count;
            break;
        case MX_OBJ_TYPE_EVENT:
        case MX_OBJ_TYPE_COUNTER:
            find_holders(g, o->koid, w, NULL);
            // With subscriptions: whatever happens to another object
            w->outside |= found < h->handle_count || strncmp(h->info, "subscriptions=", 14) == 0;
            break;
        case MX_OBJ_TYPE_PROCESS:
            if((o->signals & MX_SIGNAL_TERMINATED) && sscanf(h->info, "pid=%d", &pid) == 1)
                add_waker(w, pid);
            else
                w->outside = 1;
            break;
        default:
            w->outside = 1;
    }
}

static void find_wakers(const graph_t *g, const mx_wait_record_t *t, wakers_t *w) {
    memset(w, 0, sizeof(*w));
    if(is(t, "mutex")) {
        if(t->owner_tid)
            add_waker(w, t->owner_tid);
        else
            w->outside = 1;         // it is free: the thread is about to get it
    } else if(is(t, "futex") && t->address) {
        add_waker(w, t->pid);
    } else if(is(t, "waitpid")) {
        for(uint32_t i = 0; i < g->nprocs; i++)
            if(g->procs[i].ppid == t->pid)
                add_waker(w, g->procs[i].pid);
        w->outside |= w->n == 0;
    } else if(is(t, "handles") && t->objects) {
        for(uint32_t i = 0; i < g->nobjects; i++)
            if(g->objects[i].tid == t->tid)
                object_wakers(g, &g->objects[i], w);
        w->outside |= w->n == 0;
    } else {
        w->outside = 1;
    }
}

static int thread_alive(const graph_t *g, int32_t tid) {
    for(uint32_t i = 0; i < g->nwaits; i++)
        if(g->waits[i].tid == tid)
            return g->alive[i];
    return 1;
}

static int can_wake(const graph_t *g, const mx_wait_record_t *t) {
    wakers_t w;
    if(t->timeout_ms >= 0)
        return 1;
    find_wakers(g, t, &w);
    int alive = w.outside;
    for(int i = 0; i < w.n && !alive; i++)
        alive = is(t, "mutex") ? thread_alive(g, w.id[i]) : process_alive(g, w.id[i], t->tid);
    return alive;
}

// From those that something outside wakes to those they can wake, until nothing changes
static void find_alive(graph_t *g) {
    for(int changed = 1; changed;) {
        changed = 0;
        for(uint32_t i = 0; i < g->nwaits; i++)
            if(!g->alive[i] && can_wake(g, &g->waits[i]))
                g->alive[i] = changed = 1;
    }
}

/* ---- Printing ---- */

// "17 netd, 20 fontd", or what else wakes it
static void wakers_text(const graph_t *g, const mx_wait_record_t *t, char *out, int len) {
    wakers_t w;
    find_wakers(g, t, &w);
    int n = 0;
    out[0] = 0;
    for(int i = 0; i < w.n && n < len - 1; i++) {
        int32_t pid = w.id[i];
        for(uint32_t k = 0; is(t, "mutex") && k < g->nwaits; k++)
            if(g->waits[k].tid == w.id[i])
                pid = g->waits[k].pid;
        const mx_process_record_t *p = process(g, pid);
        n += snprintf(out + n, (size_t) (len - n), "%s%d %s", n ? ", " : "", w.id[i], p ? p->name : "?");
    }
    if(w.outside && n < len - 1 && (is(t, "mutex") || is(t, "handles") || is(t, "futex")))
        snprintf(out + n, (size_t) (len - n), "%s", n ? "..." : "-");
}

static void what_text(const graph_t *g, const mx_wait_record_t *t, char *out, int len) {
    int n = snprintf(out, (size_t) len, "%s", t->what);
    if(t->address)
        snprintf(out + n, (size_t) (len - n), " 0x%lx", UL(t->address));
    int shown = 0;
    for(uint32_t i = 0; i < g->nobjects && n < len - 1; i++) {
        const mx_wait_object_record_t *o = &g->objects[i];
        if(o->tid != t->tid)
            continue;
        if(shown++ == 2) {
            snprintf(out + n, (size_t) (len - n), " (%u)", t->objects);
            break;
        }
        n += snprintf(out + n, (size_t) (len - n), " %s %lu", mx_obj_type_name(o->type), UL(o->koid));
    }
}

// The functions that lead to every sleep say nothing
static int is_plumbing(const char *f) {
    static const char *const names[] = {"sched_yield", "sleep_inner", "do_sleep", "syscall_disp", "isr_dispatch",
                                        "isr_common.from_kernel"};
    for(unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if(strcmp(f, names[i]) == 0)
            return 1;
    return strncmp(f, "waitq_sleep", 11) == 0;
}

static void print_wait(const graph_t *g, const mx_wait_record_t *t, int stack) {
    char what[64], who[96], timeout[16] = "-";
    what_text(g, t, what, sizeof(what));
    wakers_text(g, t, who, sizeof(who));
    if(t->timeout_ms >= 0)
        snprintf(timeout, sizeof(timeout), "%ld", (long) t->timeout_ms);
    printf("%5d %5d %-14s %10lu %8s  %-36s %s\n", t->pid, t->tid, t->name, UL(t->asleep_ms), timeout, what, who);
    if(!stack)
        return;
    printf("            ");
    for(int i = 0; i < MX_WAIT_FRAMES && t->stack[i][0]; i++)
        if(!is_plumbing(t->stack[i]))
            printf(" %s", t->stack[i]);
    printf("\n");
}

static void print_header(void) {
    printf("  PID   TID NAME            ASLEEP MS  TIMEOUT  WAITS FOR                            CAN BE WOKEN BY\n");
}

int count_stuck(int print) {
    graph_t first, g;
    load(&first);
    find_alive(&first);
    int stuck = 0;
    for(uint32_t i = 0; i < first.nwaits; i++)
        stuck += !first.alive[i];
    if(stuck == 0) {
        unload(&first);
        return 0;
    }
    // The lists were not made at the same moment: only who is in the same sleep a bit
    // later, and still can't wake, is stuck
    sleep_ms(200);
    load(&g);
    find_alive(&g);
    stuck = 0;
    for(uint32_t i = 0; i < g.nwaits; i++) {
        int before = 0;
        for(uint32_t k = 0; k < first.nwaits; k++)
            before |= first.waits[k].tid == g.waits[i].tid && !first.alive[k] &&
                      g.waits[i].asleep_ms >= first.waits[k].asleep_ms + 200;
        if(g.alive[i] || !before)
            continue;
        if(stuck++ == 0 && print) {
            printf("These threads wait for each other, nothing can wake them any more:\n");
            print_header();
        }
        if(print)
            print_wait(&g, &g.waits[i], 1);
    }
    unload(&first);
    unload(&g);
    return stuck;
}

int show_waits(int n, char **args) {
    int stacks = 0, pid = 0;
    for(int i = 0; i < n; i++) {
        if(strcmp(args[i], "-s") == 0)
            stacks = 1;
        else
            pid = atoi(args[i]);
    }
    graph_t g;
    load(&g);
    print_header();
    for(uint32_t i = 0; i < g.nwaits; i++)
        if(pid == 0 || g.waits[i].pid == pid)
            print_wait(&g, &g.waits[i], stacks);
    unload(&g);
    printf("\n");
    return count_stuck(1) != 0;
}
