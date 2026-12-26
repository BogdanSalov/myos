/*
 * Subjects: the authority processes run with (kernel/include/proc/subject.h).
 *
 * They form a tree with the system subject at the root. A new one is derived
 * from a subject the caller holds a handle to, and every check walks from the
 * subject up to the root, so a derived subject can never do more than its
 * parent, whatever rules it was given: creation has nothing to verify.
 *
 * Rules match path prefixes at component borders, the longest one decides; a
 * path no rule covers is refused. FAT names ignore the case of ASCII letters,
 * so matching does too. FAT also gives long names a second, short one
 * ("ACCOUN~1"), which no rule would match: a rule that takes access away must
 * use names that have no such alias (has_alias).
 */

#include <proc/subject.h>
#include <proc/handle.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <net/uaccess.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <panic.h>

#define SUBJECT_MAX_DEPTH   16

typedef struct {
    char *path;                 // normalized, "" for the root
    int len;
    uint32_t rights;
} rule_t;

struct subject {
    kobject_t obj;              // first: the handle code sees a kobject_t
    subject_t *parent;          // referenced; the system subject for the first level
    int depth;
    uint32_t privs;
    uint64_t badge;
    char name[H_SUBJECT_NAME_MAX];
    uint32_t nrules;            // 0: no limit of its own
    rule_t *rules;
};

static subject_t *system_subject;

#define SO(o)   ((subject_t *) (o))

static void subject_destroy(kobject_t *o) {
    subject_t *s = SO(o);
    for(uint32_t i = 0; i < s->nrules; i++)
        kfree(s->rules[i].path);
    kfree(s->rules);
    subject_put(s->parent);
    kfree(s);
}

static void subject_describe(kobject_t *o, kobj_desc_t *d) {
    subject_t *s = SO(o);
    d->peer = s->parent ? s->parent->obj.koid : 0;
    snprintf(d->info, sizeof(d->info), "name=%s", s->name);
}

static const kobject_ops_t subject_ops = {
    .name = "subject",
    .destroy = subject_destroy,
    .describe = subject_describe,
};

static subject_t *subject_alloc(void) {
    subject_t *s = kmalloc(sizeof(subject_t));
    if(s == NULL)
        return NULL;
    memset(s, 0, sizeof(*s));
    kobj_init(&s->obj, H_TYPE_SUBJECT, &subject_ops, 0);
    return s;
}

void subject_init(void) {
    system_subject = subject_alloc();
    ASSERT(system_subject != NULL);
    system_subject->privs = H_SUBJECT_PRIV_ALL;
    strcpy(system_subject->name, "system");
}

subject_t *subject_get(subject_t *s) {
    if(s)
        kobj_get(&s->obj);
    return s;
}

void subject_put(subject_t *s) {
    if(s)
        kobj_put(&s->obj);
}

subject_t *subject_current(void) {
    process_t *p = get_cur_proc();
    return p ? p->subject : NULL;
}

int subject_privileged(uint32_t privs) {
    // Masked with the parent's when it was made: no walk needed
    subject_t *s = subject_current();
    return s == NULL || (s->privs & privs) == privs;
}

/* ---- Path rules ---- */

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

// The first len characters of path are prefix, up to a component border
static int covers(const char *prefix, int len, const char *path) {
    for(int i = 0; i < len; i++)
        if(lower(prefix[i]) != lower(path[i]))
            return 0;
    return path[len] == 0 || path[len] == '/';
}

static uint32_t rights_of(const rule_t *rules, uint32_t n, const char *path) {
    const rule_t *best = NULL;
    for(uint32_t i = 0; i < n; i++)
        if((best == NULL || rules[i].len > best->len) && covers(rules[i].path, rules[i].len, path))
            best = &rules[i];
    return best ? best->rights : 0;
}

int subject_path_check(const char *path, uint32_t want) {
    for(subject_t *s = subject_current(); s; s = s->parent)
        if(s->nrules && (rights_of(s->rules, s->nrules, path) & want) != want)
            return -EACCES;
    return 0;
}

int subject_path_visible(const char *path) {
    int len = strlen(path);
    for(subject_t *s = subject_current(); s; s = s->parent) {
        if(s->nrules == 0 || (rights_of(s->rules, s->nrules, path) & H_SUBJECT_PATH_LIST))
            continue;
        uint32_t i = 0;
        while(i < s->nrules && !((s->rules[i].rights & H_SUBJECT_PATH_LIST) && s->rules[i].len > len &&
                                 covers(path, len, s->rules[i].path)))
            i++;
        if(i == s->nrules)
            return 0;
    }
    return 1;
}

int subject_name_check(const char *path) {
    subject_t *s = subject_current();
    if(s == NULL)
        return 0;
    char dir[VFS_PATH_LEN];
    int len = strlen(path);
    if(len >= VFS_PATH_LEN)
        return -EACCES;
    strcpy(dir, path);
    int d = len;
    while(d > 0 && dir[d] != '/')
        d--;
    dir[d] = 0;
    if(subject_path_check(path, H_SUBJECT_PATH_WRITE) < 0 || subject_path_check(dir, H_SUBJECT_PATH_WRITE) < 0)
        return -EACCES;
    for(; s; s = s->parent)
        for(uint32_t i = 0; i < s->nrules; i++)
            if(s->rules[i].len > len && covers(path, len, s->rules[i].path) &&
               (s->rules[i].rights & H_SUBJECT_PATH_ALL) != H_SUBJECT_PATH_ALL)
                return -EACCES;
    return 0;
}

// A component of path isn't a plain 8.3 name: FAT may know the file by another one too
static int has_alias(const char *path) {
    while(*path) {
        int base = 0, ext = -1;
        for(path++; *path && *path != '/'; path++) {
            char c = lower(*path);
            if(c == '.' && base > 0 && ext < 0)
                ext = 0;
            else if((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
                ext < 0 ? base++ : ext++;
            else
                return 1;
        }
        if(base > 8 || ext > 3)
            return 1;
    }
    return 0;
}

/* ---- Who controls whom ---- */

int subject_within(const subject_t *s, const subject_t *by) {
    if(by == NULL || by == system_subject)
        return 1;
    for(; s; s = s->parent)
        if(s == by)
            return 1;
    return 0;
}

int subject_controls(process_t *p) {
    return subject_within(p->subject, subject_current());
}

void subject_text(process_t *p, char *out, int size) {
    subject_t *s = p->subject ? p->subject : system_subject;
    snprintf(out, size, "%lu %lx %s", (unsigned long) s->obj.koid, (unsigned long) s->badge, s->name);
}

/* ---- System calls ---- */

int subject_from_handle(int h, subject_t **out) {
    kobject_t *o;
    int r = handle_get(get_cur_proc(), h, H_TYPE_SUBJECT, H_RIGHT_WRITE, &o, NULL);
    if(r < 0)
        return r;
    *out = SO(o);
    if(*out == system_subject) {
        kobj_put(o);
        *out = NULL;            // process_t.subject of the system's processes
    }
    return 0;
}

uint64_t sys_subject_self(void) {
    subject_t *s = subject_current();
    if(s == NULL)
        s = system_subject;
    return (uint64_t) (int64_t) handle_create(get_cur_proc(), &s->obj, H_RIGHTS_SUBJECT);
}

// Copies the rules of the program into s: 0 or -errno (what was copied goes with s)
static int copy_rules(subject_t *s, uint64_t urules, uint32_t n) {
    if(n == 0)
        return 0;
    s->rules = kmalloc(n * sizeof(rule_t));
    if(s->rules == NULL)
        return -ENOMEM;
    process_t *me = get_cur_proc();
    char path[VFS_PATH_LEN];
    for(uint32_t i = 0; i < n; i++) {
        h_subject_rule_t u;
        if(copy_from_user(&u, (const void *) (urules + i * sizeof(u)), sizeof(u)) < 0)
            return -EFAULT;
        size_t len = vmm_user_str_ok(proc_pdir(me), (char *) u.path, VFS_PATH_LEN);
        if(len == 0)
            return -EFAULT;
        memcpy(path, (const char *) u.path, len);
        path[VFS_PATH_LEN - 1] = 0;
        if(path[0] != '/' || (u.rights & ~H_SUBJECT_PATH_ALL) || u.reserved)
            return -EINVAL;
        vfs_normalize_path(path);
        rule_t *r = &s->rules[i];
        r->len = strlen(path);
        r->rights = u.rights;
        if(r->rights & H_SUBJECT_PATH_READ)
            r->rights |= H_SUBJECT_PATH_LIST;
        r->path = kmalloc(r->len + 1);
        if(r->path == NULL)
            return -ENOMEM;
        strcpy(r->path, path);
        s->nrules = i + 1;
    }
    // What a rule takes from the one around it must not be reachable by an alias
    for(uint32_t i = 0; i < n; i++) {
        uint32_t around = 0;
        int best = -1;
        for(uint32_t j = 0; j < n; j++) {
            if(s->rules[j].len < s->rules[i].len && s->rules[j].len > best &&
               covers(s->rules[j].path, s->rules[j].len, s->rules[i].path)) {
                best = s->rules[j].len;
                around = s->rules[j].rights;
            }
        }
        if((around & ~s->rules[i].rights) && has_alias(s->rules[i].path))
            return -EINVAL;
    }
    return 0;
}

uint64_t sys_subject_create(uint64_t uargs) {
    h_subject_args_t a;
    if(copy_from_user(&a, (const void *) uargs, sizeof(a)) < 0)
        return (uint64_t) -EFAULT;
    if(a.size != sizeof(a) || a.nrules > H_SUBJECT_MAX_RULES || (a.flags & ~H_SUBJECT_SET_IDENTITY) ||
       (a.privs & ~H_SUBJECT_PRIV_ALL))
        return (uint64_t) -EINVAL;
    subject_t *parent;
    if(a.parent == H_INVALID) {
        parent = subject_get(subject_current());
    } else {
        int r = subject_from_handle(a.parent, &parent);
        if(r < 0)
            return (uint64_t) (int64_t) r;
    }
    if(parent == NULL)
        parent = subject_get(system_subject);

    int r = 0;
    subject_t *s = NULL;
    if((a.flags & H_SUBJECT_SET_IDENTITY) && !(parent->privs & H_SUBJECT_PRIV_IDENTITY))
        r = -EPERM;
    else if(parent->depth + 1 >= SUBJECT_MAX_DEPTH)
        r = -EMFILE;
    else if((s = subject_alloc()) == NULL)
        r = -ENOMEM;
    if(r < 0) {
        subject_put(parent);
        return (uint64_t) (int64_t) r;
    }
    s->parent = parent;                     // our reference goes to s
    s->depth = parent->depth + 1;
    s->privs = a.privs & parent->privs;
    if(a.flags & H_SUBJECT_SET_IDENTITY) {
        s->badge = a.badge;
        memcpy(s->name, a.name, sizeof(s->name));
        s->name[sizeof(s->name) - 1] = 0;
        // Shown in text files of /proc: one word
        for(char *c = s->name; *c; c++)
            if(*c <= ' ' || *c >= 127)
                *c = '_';
    } else {
        s->badge = parent->badge;
        memcpy(s->name, parent->name, sizeof(s->name));
    }
    r = copy_rules(s, a.rules, a.nrules);
    if(r == 0)
        r = handle_create(get_cur_proc(), &s->obj, H_RIGHTS_SUBJECT);
    subject_put(s);
    return (uint64_t) (int64_t) r;
}

uint64_t sys_subject_info(uint64_t h, uint64_t info) {
    subject_t *s;
    if((int) h == H_INVALID) {
        s = subject_get(subject_current());
        if(s == NULL)
            s = subject_get(system_subject);
    } else {
        kobject_t *o;
        int r = handle_get(get_cur_proc(), (int) h, H_TYPE_SUBJECT, H_RIGHT_READ, &o, NULL);
        if(r < 0)
            return (uint64_t) (int64_t) r;
        s = SO(o);
    }
    h_subject_info_t i;
    memset(&i, 0, sizeof(i));
    i.koid = s->obj.koid;
    i.parent_koid = s->parent ? s->parent->obj.koid : 0;
    i.badge = s->badge;
    i.privs = s->privs;
    i.nrules = s->nrules;
    memcpy(i.name, s->name, sizeof(i.name));
    subject_put(s);
    return copy_to_user((void *) info, &i, sizeof(i)) < 0 ? (uint64_t) -EFAULT : 0;
}
