#include "util.h"
#include <libsys.h>

/*
 * handles [-t type] [-k koid] [pid...]   handles of the processes (all by
 *                                         default) and who shares each object
 * handles -o [-t type] [-k koid]          every live kernel object and its holders
 * handles -s                              objects per type (alive, created)
 *
 * The data comes from libsys (mx_system_list_processes,
 * mx_process_list_handles, mx_object_list, mx_object_get_stats), which reads
 * /proc/<pid>/handles and /proc/kobjects
 */

typedef struct {
    int32_t pid;
    char name[32];
    uint32_t n;
    mx_handle_record_t *h;
} proc_t;

static proc_t *procs;
static uint32_t nprocs;

static void usage(void) {
    printf("usage: handles [-t type] [-k koid] [pid...]   handles of processes (all by default)\n"
           "       handles -o [-t type] [-k koid]          every kernel object and who holds it\n"
           "       handles -s                              objects per type\n"
           "types: event timer channel vmo fd process thread\n");
}

static void die(const char *what, mx_status_t st) {
    fprintf(stderr, "handles: %s: %s\n", what, strerror(-st));
    exit(1);
}

static uint64_t parse_num(const char *s, int *ok) {
    uint64_t v = 0;
    *ok = *s != 0;
    for(; *s; s++) {
        if(*s < '0' || *s > '9') {
            *ok = 0;
            return 0;
        }
        v = v * 10 + (uint64_t) (*s - '0');
    }
    return v;
}

// Every process with its handles (a process gone meanwhile is left out)
static void load_all(void) {
    uint32_t count = 0;
    mx_status_t st = mx_system_list_processes(NULL, 0, &count);
    if(st != MX_OK)
        die("/proc", st);
    mx_process_entry_t *list = malloc((count + 16) * sizeof(mx_process_entry_t));
    uint32_t got = 0;
    if(list == NULL || (st = mx_system_list_processes(list, count + 16, &got)) != MX_OK)
        die("process list", list ? st : MX_ERR_NO_MEMORY);
    count = got < count + 16 ? got : count + 16;
    procs = malloc((count + 1) * sizeof(proc_t));
    if(procs == NULL)
        die("memory", MX_ERR_NO_MEMORY);
    for(uint32_t i = 0; i < count; i++) {
        proc_t *p = &procs[nprocs];
        p->pid = list[i].pid;
        strcpy(p->name, list[i].name);
        p->h = NULL;
        p->n = 0;
        uint32_t cap = 16, n = 0;
        while(1) {
            mx_handle_record_t *h = realloc(p->h, cap * sizeof(mx_handle_record_t));
            if(h == NULL)
                die("memory", MX_ERR_NO_MEMORY);
            p->h = h;
            st = mx_process_list_handles(p->pid, p->h, cap, &n);
            if(st != MX_OK || n <= cap)
                break;
            cap = n + 16;
        }
        if(st != MX_OK)
            continue;       // ended meanwhile
        p->n = n;
        nprocs++;
    }
    free(list);
    // By pid
    for(uint32_t i = 1; i < nprocs; i++)
        for(uint32_t j = i; j > 0 && procs[j].pid < procs[j - 1].pid; j--) {
            proc_t t = procs[j];
            procs[j] = procs[j - 1];
            procs[j - 1] = t;
        }
}

// "readable,writable" ("-" for none); terminated for processes and threads
static void signal_names(mx_obj_type_t type, mx_signals_t s, char *out, int len) {
    static const char *names[] = { "readable", "writable", "peer-closed", "error", "signaled" };
    out[0] = 0;
    int n = 0;
    for(int i = 0; i < 32; i++) {
        if(!(s & (1u << i)))
            continue;
        char tmp[16];
        const char *name = tmp;
        if(i == 4 && (type == MX_OBJ_TYPE_PROCESS || type == MX_OBJ_TYPE_THREAD))
            name = "terminated";
        else if(i < 5)
            name = names[i];
        else if(i >= 24)
            snprintf(tmp, sizeof(tmp), "user%d", i - 24);
        else
            snprintf(tmp, sizeof(tmp), "bit%d", i);
        n += snprintf(out + n, len - n, "%s%s", n ? "," : "", name);
        if(n >= len - 1)
            break;
    }
    if(n == 0)
        strcpy(out, "-");
}

static void rights_str(mx_rights_t r, char *out) {
    static const char letters[] = "rwmdtWsk";
    for(int i = 0; i < 8; i++)
        out[i] = (r & (1u << i)) ? letters[i] : '-';
    out[8] = 0;
}

/*
 * The pids holding koid, except (skip_pid, skip_handle): "12,14", and how
 * many handles were found
 */
static int holders(mx_koid_t koid, int32_t skip_pid, mx_handle_t skip_handle, char *out, int len) {
    int n = 0, found = 0;
    int32_t last = -1;
    out[0] = 0;
    for(uint32_t i = 0; i < nprocs; i++)
        for(uint32_t k = 0; k < procs[i].n; k++) {
            mx_handle_record_t *h = &procs[i].h[k];
            if(h->koid != koid || (procs[i].pid == skip_pid && h->handle == skip_handle))
                continue;
            found++;
            if(procs[i].pid == last)
                continue;
            last = procs[i].pid;
            if(n < len - 12)
                n += snprintf(out + n, len - n, "%s%d", n ? "," : "", procs[i].pid);
        }
    return found;
}

// Who else reaches the object of h: "14" (same object), "peer:12" (the other end of a channel)
static void shared_str(proc_t *p, mx_handle_record_t *h, char *out, int len) {
    char same[64], peer[64];
    holders(h->koid, p->pid, h->handle, same, sizeof(same));
    int n = snprintf(out, len, "%s", same);
    if(h->peer_koid) {
        if(holders(h->peer_koid, -1, 0, peer, sizeof(peer)) == 0)
            strcpy(peer, "in-flight");
        snprintf(out + n, len - n, "%speer:%s", n ? " " : "", peer);
    }
    if(out[0] == 0)
        strcpy(out, "-");
}

static int wanted(mx_obj_type_t type, mx_koid_t koid, mx_koid_t peer, int has_type, mx_obj_type_t ftype,
                  int has_koid, mx_koid_t fkoid) {
    if(has_type && type != ftype)
        return 0;
    if(has_koid && koid != fkoid && peer != fkoid)
        return 0;
    return 1;
}

static int show_handles(int32_t *pids, int npids, int has_type, mx_obj_type_t ftype, int has_koid, mx_koid_t fkoid) {
    printf("  PID NAME            HANDLE TYPE      KOID   RIGHTS   SIGNALS              SHARED WITH     INFO\n");
    int lines = 0, nproc = 0;
    for(uint32_t i = 0; i < nprocs; i++) {
        proc_t *p = &procs[i];
        if(npids) {
            int found = 0;
            for(int k = 0; k < npids; k++)
                found |= pids[k] == p->pid;
            if(!found)
                continue;
        }
        int any = 0;
        for(uint32_t k = 0; k < p->n; k++) {
            mx_handle_record_t *h = &p->h[k];
            if(!wanted(h->type, h->koid, h->peer_koid, has_type, ftype, has_koid, fkoid))
                continue;
            char r[9], sig[64], shared[96];
            rights_str(h->rights, r);
            signal_names(h->type, h->signals, sig, sizeof(sig));
            shared_str(p, h, shared, sizeof(shared));
            printf("%5d %-14.14s %7d %-8s %6lu  %s %-20s %-15s %s\n", p->pid, p->name, h->handle,
                   mx_obj_type_name(h->type), (unsigned long) h->koid, r, sig, shared, h->info);
            lines++;
            any = 1;
        }
        nproc += any;
    }
    printf("%d handles in %d processes\n", lines, nproc);
    return 0;
}

static int show_objects(int has_type, mx_obj_type_t ftype, int has_koid, mx_koid_t fkoid) {
    uint32_t count = 0;
    mx_status_t st = mx_object_list(NULL, 0, &count);
    if(st != MX_OK)
        die("/proc/kobjects", st);
    uint32_t cap = count + 64;
    mx_object_record_t *list = malloc(cap * sizeof(mx_object_record_t));
    if(list == NULL)
        die("memory", MX_ERR_NO_MEMORY);
    if((st = mx_object_list(list, cap, &count)) != MX_OK)
        die("/proc/kobjects", st);
    if(count > cap)
        count = cap;
    printf("KOID   TYPE      REFS HANDLES SIGNALS              HELD BY\n");
    int lines = 0;
    for(uint32_t i = 0; i < count; i++) {
        mx_object_record_t *o = &list[i];
        if(!wanted(o->type, o->koid, 0, has_type, ftype, has_koid, fkoid))
            continue;
        char sig[64], held[96];
        signal_names(o->type, o->signals, sig, sizeof(sig));
        int found = holders(o->koid, -1, 0, held, sizeof(held));
        int n = strlen(held);
        // Handles that are in no table: in channel messages
        if((uint32_t) found < o->handle_count)
            snprintf(held + n, sizeof(held) - n, "%s%u in flight", n ? " + " : "", o->handle_count - found);
        else if(o->handle_count == 0)
            strcpy(held, "(kernel only)");
        printf("%-6lu %-8s %5u %7u %-20s %s\n", (unsigned long) o->koid, mx_obj_type_name(o->type), o->ref_count,
               o->handle_count, sig, held);
        lines++;
    }
    printf("%d objects\n", lines);
    free(list);
    return 0;
}

static int show_stats(void) {
    mx_object_stats_t s;
    mx_status_t st = mx_object_get_stats(&s);
    if(st != MX_OK)
        die("/proc/kobjects", st);
    printf("TYPE       ALIVE   CREATED\n");
    for(uint32_t t = 1; t < MX_OBJ_TYPE_COUNT; t++)
        printf("%-8s %7u %9lu\n", mx_obj_type_name(t), s.live[t], (unsigned long) s.created[t]);
    printf("total    %7u\n", s.total);
    return 0;
}

int main(int argc, char **argv) {
    int objects = 0, stats = 0, has_type = 0, has_koid = 0, npids = 0, ok;
    mx_obj_type_t ftype = 0;
    mx_koid_t fkoid = 0;
    int32_t pids[32];
    for(int i = 1; i < argc; i++) {
        char *a = argv[i];
        if(strcmp(a, "-o") == 0)
            objects = 1;
        else if(strcmp(a, "-s") == 0)
            stats = 1;
        else if(strcmp(a, "-t") == 0 && i + 1 < argc) {
            if(mx_obj_type_from_name(argv[++i], &ftype) != MX_OK) {
                fprintf(stderr, "handles: unknown type %s\n", argv[i]);
                return 1;
            }
            has_type = 1;
        } else if(strcmp(a, "-k") == 0 && i + 1 < argc) {
            fkoid = parse_num(argv[++i], &ok);
            if(!ok) {
                usage();
                return 1;
            }
            has_koid = 1;
        } else if(strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage();
            return 0;
        } else {
            uint64_t pid = parse_num(a, &ok);
            if(!ok || npids == 32) {
                usage();
                return 1;
            }
            pids[npids++] = (int32_t) pid;
        }
    }
    if(stats)
        return show_stats();
    load_all();
    if(objects)
        return show_objects(has_type, ftype, has_koid, fkoid);
    return show_handles(pids, npids, has_type, ftype, has_koid, fkoid);
}
