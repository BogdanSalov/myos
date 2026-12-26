/*
 * libsys: inspection of kernel objects and handles. The kernel shows them as
 * text in /proc (kernel/fs/procfs.c: /proc/<pid>/handles from kernel/proc/handle.c
 * handle_text, /proc/kobjects from kernel/proc/kobject.c kobj_text); this file reads
 * and parses that text into the mx_*_record_t structs, so programs don't
 * depend on its layout. No C library: raw open/read/getdents64
 */

#include "sys.h"

#define RD_O_RDONLY     0
#define RD_O_DIRECTORY  0200000
#define RD_O_CLOEXEC    02000000

static const char *type_names[MX_OBJ_TYPE_COUNT] = {
    "none", "event", "timer", "channel", "vmo", "fd", "process", "thread",
    "surface", "subject", "device", "irq", "dma", "port", "counter", "aspace",
};

const char *mx_obj_type_name(mx_obj_type_t type) {
    return type < MX_OBJ_TYPE_COUNT ? type_names[type] : "?";
}

static int str_eq(const char *a, const char *b) {
    while(*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

mx_status_t mx_obj_type_from_name(const char *name, mx_obj_type_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_OBJ_TYPE_NONE;
    if(name == 0)
        return MX_ERR_INVALID_ARGS;
    for(uint32_t i = 1; i < MX_OBJ_TYPE_COUNT; i++)
        if(str_eq(name, type_names[i])) {
            *out = i;
            return MX_OK;
        }
    return MX_ERR_INVALID_ARGS;
}

/* ---- Reading a text file line by line ---- */

typedef struct {
    int fd;
    int pos, len;
    char buf[1024];
} reader_t;

static mx_status_t rd_open(reader_t *r, const char *path) {
    long fd = mx_syscall3(MX_SYS_OPEN, path, RD_O_RDONLY | RD_O_CLOEXEC, 0);
    if(fd < 0)
        return (mx_status_t) fd;
    r->fd = (int) fd;
    r->pos = r->len = 0;
    return MX_OK;
}

static void rd_close(reader_t *r) {
    mx_syscall1(MX_SYS_CLOSE, r->fd);
}

/**
 * The next line without its '\n' into line (cut to max - 1 characters, the
 * rest skipped): its length, -1 at the end of the file
 */
static int rd_line(reader_t *r, char *line, int max) {
    int n = 0, any = 0;
    while(1) {
        if(r->pos == r->len) {
            long got = mx_syscall3(MX_SYS_READ, r->fd, r->buf, sizeof(r->buf));
            if(got <= 0)
                break;
            r->pos = 0;
            r->len = (int) got;
        }
        any = 1;
        char c = r->buf[r->pos++];
        if(c == '\n')
            break;
        if(n < max - 1)
            line[n++] = c;
    }
    line[n] = 0;
    return any ? n : -1;
}

/* ---- Parsing ---- */

static const char *skip_spaces(const char *s) {
    while(*s == ' ' || *s == '\t')
        s++;
    return s;
}

static int is_digit(char c) {
    return c >= '0' && c <= '9';
}

// A decimal number at *s (after spaces): 1 and *s after it, 0 if none
static int parse_u64(const char **s, uint64_t *out) {
    const char *p = skip_spaces(*s);
    if(!is_digit(*p))
        return 0;
    uint64_t v = 0;
    while(is_digit(*p))
        v = v * 10 + (uint64_t) (*p++ - '0');
    *out = v;
    *s = p;
    return 1;
}

// "0x..." at *s (after spaces)
static int parse_hex32(const char **s, uint32_t *out) {
    const char *p = skip_spaces(*s);
    if(p[0] != '0' || (p[1] != 'x' && p[1] != 'X'))
        return 0;
    p += 2;
    uint32_t v = 0;
    int digits = 0;
    while(1) {
        char c = *p;
        int d;
        if(is_digit(c))
            d = c - '0';
        else if(c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if(c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else
            break;
        v = (v << 4) | (uint32_t) d;
        p++;
        digits++;
    }
    if(!digits)
        return 0;
    *out = v;
    *s = p;
    return 1;
}

// Bare hexadecimal digits at *s (after spaces), as in /proc/<pid>/threads
static int parse_hex64(const char **s, uint64_t *out) {
    const char *p = skip_spaces(*s);
    uint64_t v = 0;
    int digits = 0;
    while(1) {
        char c = *p;
        int d;
        if(is_digit(c))
            d = c - '0';
        else if(c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if(c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else
            break;
        v = (v << 4) | (uint64_t) d;
        p++;
        digits++;
    }
    if(!digits)
        return 0;
    *out = v;
    *s = p;
    return 1;
}

// A word at *s (after spaces) into out (cut to max - 1): its length
static int parse_word(const char **s, char *out, int max) {
    const char *p = skip_spaces(*s);
    int n = 0;
    while(*p && *p != ' ' && *p != '\t') {
        if(n < max - 1)
            out[n++] = *p;
        p++;
    }
    out[n] = 0;
    *s = p;
    return n;
}

static mx_obj_type_t type_of(const char *name) {
    mx_obj_type_t t = MX_OBJ_TYPE_NONE;
    mx_obj_type_from_name(name, &t);
    return t;
}

static void copy_str(char *dst, const char *src, int max) {
    int n = 0;
    while(src[n] && n < max - 1) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = 0;
}

// "/proc/<pid>/<file>" (pid 0: self)
static void proc_path(char *out, int32_t pid, const char *file) {
    const char *pre = "/proc/";
    int n = 0;
    while(*pre)
        out[n++] = *pre++;
    if(pid <= 0) {
        const char *self = "self";
        while(*self)
            out[n++] = *self++;
    } else {
        char digits[12];
        int d = 0;
        uint32_t v = (uint32_t) pid;
        do {
            digits[d++] = (char) ('0' + v % 10);
            v /= 10;
        } while(v);
        while(d)
            out[n++] = digits[--d];
    }
    out[n++] = '/';
    while(*file)
        out[n++] = *file++;
    out[n] = 0;
}

/* ---- The calls ---- */

/*
 * A line of /proc/<pid>/handles:
 *   handle type koid rights signals handles peer info...
 * rights: 8 letters rwmdtWsk, '-' for a missing one (bit i = position i);
 * signals 0x%08x; peer a koid or '-'
 */
static int parse_handle_line(const char *s, mx_handle_record_t *r) {
    uint64_t v, koid, count;
    char type[16], rights[16], peer[24];
    uint32_t sig;
    if(!parse_u64(&s, &v) || !parse_word(&s, type, sizeof(type)) || !parse_u64(&s, &koid) ||
       parse_word(&s, rights, sizeof(rights)) != 8 || !parse_hex32(&s, &sig) || !parse_u64(&s, &count) ||
       !parse_word(&s, peer, sizeof(peer)))
        return 0;
    r->handle = (mx_handle_t) v;
    r->type = type_of(type);
    r->koid = koid;
    r->rights = 0;
    for(int i = 0; i < 8; i++)
        if(rights[i] != '-')
            r->rights |= 1u << i;
    r->signals = sig;
    r->handle_count = (uint32_t) count;
    r->reserved = 0;
    r->peer_koid = 0;
    const char *pp = peer;
    if(is_digit(peer[0]))
        parse_u64(&pp, &r->peer_koid);
    copy_str(r->info, skip_spaces(s), sizeof(r->info));
    return 1;
}

mx_status_t mx_process_list_handles(int32_t pid, mx_handle_record_t *out, uint32_t max, uint32_t *count) {
    if(count == 0 || (out == 0 && max))
        return MX_ERR_INVALID_ARGS;
    *count = 0;
    char path[40];
    proc_path(path, pid, "handles");
    reader_t r;
    mx_status_t st = rd_open(&r, path);
    if(st < 0)
        return st;
    char line[160];
    uint32_t n = 0;
    mx_handle_record_t rec;
    while(rd_line(&r, line, sizeof(line)) >= 0) {
        if(!parse_handle_line(line, &rec))
            continue;       // the header
        if(n < max)
            out[n] = rec;
        n++;
    }
    rd_close(&r);
    *count = n;
    return MX_OK;
}

/*
 * A line of /proc/<pid>/threads:
 *   tid state cpu wait timeout cpu_ms user_ms sys_ms vcsw ivcsw start_ms
 *   stack_kb sigpnd sigblk affinity tls (the last four in hex, no 0x;
 *   timeout '-' or ms)
 */
static int parse_thread_line(const char *s, mx_thread_record_t *r) {
    static const char *states[] = {"running", "ready", "sleeping", "exited"};
    uint64_t tid, cpu;
    char state[16], timeout[24];
    if(!parse_u64(&s, &tid) || !parse_word(&s, state, sizeof(state)) || !parse_u64(&s, &cpu) ||
       !parse_word(&s, r->wait, sizeof(r->wait)) || !parse_word(&s, timeout, sizeof(timeout)))
        return 0;
    if(!parse_u64(&s, &r->cpu_ms) || !parse_u64(&s, &r->user_ms) || !parse_u64(&s, &r->sys_ms) ||
       !parse_u64(&s, &r->voluntary_switches) || !parse_u64(&s, &r->involuntary_switches) ||
       !parse_u64(&s, &r->start_ms) || !parse_u64(&s, &r->stack_kb))
        return 0;
    if(!parse_hex64(&s, &r->sig_pending) || !parse_hex64(&s, &r->sig_blocked) ||
       !parse_hex64(&s, &r->affinity) || !parse_hex64(&s, &r->tls))
        return 0;
    r->tid = (int32_t) tid;
    r->cpu = (int32_t) cpu;
    r->state = MX_THREAD_SLEEPING;
    for(uint32_t i = 0; i < 4; i++)
        if(str_eq(state, states[i]))
            r->state = i;
    r->timeout_ms = -1;
    const char *t = timeout;
    uint64_t ms;
    if(parse_u64(&t, &ms))
        r->timeout_ms = ms > 0x7fffffff ? 0x7fffffff : (int32_t) ms;
    return 1;
}

mx_status_t mx_process_list_threads(int32_t pid, mx_thread_record_t *out, uint32_t max, uint32_t *count) {
    if(count == 0 || (out == 0 && max))
        return MX_ERR_INVALID_ARGS;
    *count = 0;
    char path[40];
    proc_path(path, pid, "threads");
    reader_t r;
    mx_status_t st = rd_open(&r, path);
    if(st < 0)
        return st;
    char line[256];
    uint32_t n = 0;
    mx_thread_record_t rec;
    while(rd_line(&r, line, sizeof(line)) >= 0) {
        if(!parse_thread_line(line, &rec))
            continue;       // the header
        if(n < max)
            out[n] = rec;
        n++;
    }
    rd_close(&r);
    *count = n;
    return MX_OK;
}

/*
 * /proc/kobjects: "type live created" lines, "total N", a blank line, then
 * "koid type refs handles 0xsignals peer info" per object (peer a koid or '-')
 */
static mx_status_t read_kobjects(mx_object_stats_t *stats, mx_object_record_t *out, uint32_t max, uint32_t *count) {
    if(count)
        *count = 0;
    if(stats) {
        for(uint32_t i = 0; i < MX_OBJ_TYPE_COUNT; i++) {
            stats->live[i] = 0;
            stats->created[i] = 0;
        }
        stats->total = 0;
        stats->reserved = 0;
    }
    reader_t r;
    mx_status_t st = rd_open(&r, "/proc/kobjects");
    if(st < 0)
        return st;
    char line[160];
    uint32_t n = 0;
    int objects = 0;            // past the blank line
    while(rd_line(&r, line, sizeof(line)) >= 0) {
        const char *s = line;
        if(line[0] == 0) {
            objects = 1;
            continue;
        }
        if(!objects) {
            char name[16];
            uint64_t live, created;
            parse_word(&s, name, sizeof(name));
            if(!parse_u64(&s, &live))
                continue;       // the header
            if(stats && str_eq(name, "total"))
                stats->total = (uint32_t) live;
            else if(stats && parse_u64(&s, &created)) {
                mx_obj_type_t t = type_of(name);
                if(t != MX_OBJ_TYPE_NONE) {
                    stats->live[t] = (uint32_t) live;
                    stats->created[t] = created;
                }
            }
            continue;
        }
        if(stats)
            break;              // only the counts were wanted
        uint64_t koid, refs, handles;
        uint32_t sig;
        char type[16], peer[24];
        if(!parse_u64(&s, &koid) || !parse_word(&s, type, sizeof(type)) || !parse_u64(&s, &refs) ||
           !parse_u64(&s, &handles) || !parse_hex32(&s, &sig))
            continue;
        if(n < max) {
            out[n].koid = koid;
            out[n].type = type_of(type);
            out[n].signals = sig;
            out[n].ref_count = (uint32_t) refs;
            out[n].handle_count = (uint32_t) handles;
            out[n].peer_koid = 0;
            out[n].info[0] = 0;
            if(parse_word(&s, peer, sizeof(peer))) {
                const char *pp = peer;
                if(is_digit(peer[0]))
                    parse_u64(&pp, &out[n].peer_koid);
                copy_str(out[n].info, skip_spaces(s), sizeof(out[n].info));
            }
        }
        n++;
    }
    rd_close(&r);
    if(count)
        *count = n;
    return MX_OK;
}

mx_status_t mx_object_get_stats(mx_object_stats_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return read_kobjects(out, 0, 0, 0);
}

mx_status_t mx_object_list(mx_object_record_t *out, uint32_t max, uint32_t *count) {
    if(count == 0 || (out == 0 && max))
        return MX_ERR_INVALID_ARGS;
    return read_kobjects(0, out, max, count);
}

// The "Name:" of /proc/<pid>/status into name ("?" if it can't be read)
static void process_name(int32_t pid, char *name, int max) {
    char path[40], line[96];
    copy_str(name, "?", max);
    proc_path(path, pid, "status");
    reader_t r;
    if(rd_open(&r, path) < 0)
        return;
    while(rd_line(&r, line, sizeof(line)) >= 0) {
        const char *k = "Name:";
        int i = 0;
        while(k[i] && line[i] == k[i])
            i++;
        if(k[i] == 0) {
            copy_str(name, skip_spaces(line + i), max);
            break;
        }
    }
    rd_close(&r);
}

// struct linux_dirent64 (getdents64)
typedef struct {
    uint64_t ino;
    int64_t off;
    unsigned short reclen;
    unsigned char type;
    char name[];
} dirent64_t;

mx_status_t mx_system_list_processes(mx_process_entry_t *out, uint32_t max, uint32_t *count) {
    if(count == 0 || (out == 0 && max))
        return MX_ERR_INVALID_ARGS;
    *count = 0;
    long fd = mx_syscall3(MX_SYS_OPEN, "/proc", RD_O_RDONLY | RD_O_DIRECTORY | RD_O_CLOEXEC, 0);
    if(fd < 0)
        return (mx_status_t) fd;
    char buf[2048] __attribute__((aligned(8)));
    uint32_t n = 0;
    long got;
    while((got = mx_syscall3(MX_SYS_GETDENTS64, fd, buf, sizeof(buf))) > 0) {
        for(long off = 0; off < got;) {
            dirent64_t *d = (dirent64_t *) (buf + off);
            off += d->reclen;
            const char *s = d->name;
            uint64_t pid;
            if(!parse_u64(&s, &pid) || *s != 0)
                continue;       // not a process directory
            if(n < max) {
                out[n].pid = (int32_t) pid;
                process_name((int32_t) pid, out[n].name, sizeof(out[n].name));
            }
            n++;
        }
    }
    mx_syscall1(MX_SYS_CLOSE, fd);
    if(got < 0)
        return (mx_status_t) got;
    *count = n;
    return MX_OK;
}
