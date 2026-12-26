#ifndef PROC_SUBJECT_H
#define PROC_SUBJECT_H

#include <types.h>
#include <proc/kobject.h>

/*
 * Subjects (kernel/proc/subject.c, kernel/include/shared/handle.h for the
 * programs' side): on whose behalf a process runs. The kernel knows no users:
 * a subject is an object with privileges, path rules and a parent, and its
 * badge means something only to the programs that read it.
 *
 * process_t.subject never changes once the process can run, and a subject
 * never changes at all, so both are read without locks. NULL is the system
 * subject (the kernel, init and what they start): nothing is refused to it.
 */

struct proc;
struct info_buf;
typedef struct subject subject_t;

// Makes the system subject's object (before the first program)
void subject_init(void);
subject_t *subject_get(subject_t *s);       // s (NULL is fine)
void subject_put(subject_t *s);             // only frees memory: any context
// The subject of the running process (NULL: the system)
subject_t *subject_current(void);

// The running process has every privilege of the mask (H_SUBJECT_PRIV_*)?
int subject_privileged(uint32_t privs);
/*
 * Path rules, for the running process. path is normalized ("" is the root);
 * want: H_SUBJECT_PATH_READ / WRITE / LIST. Every ancestor of the subject must allow
 * it too. 0 or -EACCES
 */
int subject_path_check(const char *path, uint32_t want);
// It may know that path exists: it can list it, or something inside it
int subject_path_visible(const char *path);
/*
 * The name path may be made, removed or replaced: it and its directory are
 * writable, and no rule inside it is stricter (moving a directory would take
 * the files out of that rule). 0 or -EACCES
 */
int subject_name_check(const char *path);

// s is by, or was derived from it (NULL by: always)
int subject_within(const subject_t *s, const subject_t *by);
// The running process may signal p and look inside it
int subject_controls(struct proc *p);

// The object of p's subject (the system's too), referenced
kobject_t *subject_object(struct proc *p);
// The subject_* fields of r for s
void subject_status(const subject_t *s, mx_process_record_t *r);
// MX_INFO_SUBJECT
int subject_info(kobject_t *o, struct info_buf *b);
// The subject behind handle h of the caller (H_RIGHT_WRITE: to start programs
// in it), referenced (NULL for the system one): 0 or -errno
int subject_from_handle(int h, subject_t **out);

uint64_t sys_subject_self(void);
uint64_t sys_subject_create(uint64_t args);

#endif
