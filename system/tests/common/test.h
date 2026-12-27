/*
 * What the test programs share (system/tests/<name>test, one for each part of the
 * system). Each has a table of groups and is started by systest, or by hand:
 *
 *     memtest                all its groups
 *     memtest mmap,shm       only these
 *     memtest say hello      a mode: the tests start their own program again with these
 *
 * The last line is "memtest: N failed", which is also the exit code (at most 100).
 * No group needs what another one leaves behind
 */

#ifndef TEST_H
#define TEST_H

#include <signal.h>
#include <libsys.h>

typedef struct test_group {
    const char *name;
    void (*run)(void);
    // It counts free memory, and the first use of some things takes a page or two that
    // stay taken: it runs once without a word first (what is really lost is lost every time)
    int rehearse;
} test_group_t;

typedef struct test_mode {
    const char *name;
    int (*run)(int argc, char **argv);      // argv[1] is the name
} test_mode_t;

// In every test program, the last entry is {0}
extern const test_group_t test_groups[];
extern const test_mode_t test_modes[];

// Modes that every program has: "code N" ends with N, "say TEXT" prints it, "sleep" until
// it is killed, "execpid PID" ends with 0 if that is its pid
extern char *test_self;             // the path of this program, for spawn and exec
extern const char *test_name;       // the name in it
extern int test_failed;
void check(const char *what, int ok);

// The records of a topic of the system object (malloc'ed; never NULL, n: 0 if it failed)
void *system_records(uint32_t topic, uint32_t *n);

/* ---- Memory: that nothing is lost ---- */

void mem_info(mx_memory_info_t *s);
int nothing_lost(const mx_memory_info_t *before, const mx_memory_info_t *after);
void mem_settled(const mx_memory_info_t *before, mx_memory_info_t *after);
void *raw_sbrk(long increment);

/* ---- Files ---- */

#define STAT_NONE   0
#define STAT_FILE   1
#define STAT_DIR    2
int path_type(const char *path);
int dir_type_of(const char *dir, const char *name);
int dir_has(const char *dir, const char *name, int is_dir);
int dir_count(const char *dir);
void read_text(const char *path, char *buf, int max);
int read_all(const char *path, char *buf, int size);
int write_file(const char *path, const char *text);
int file_is(const char *path, const char *want);
long number_after(const char *text, const char *label);

/* ---- Programs ---- */

int fork_wait(int pid);
int exec_child(char *path, char **argv, char **envp);
int in_child(void (*fn)(void *), void *arg);
void touch_read(void *p);
void touch_write(void *p);
int run_output(char **argv, char **envp, char *out, int size);
void exit_on_signal(int sig);
sigset_t sigmask(int sig);

/* ---- Terminals and descriptors ---- */

int poll1(int fd, int events, int timeout);
long drain(int fd, char *buf, long size);
int read_until(int fd, char *buf, long size, const char *want, int ms);
int run_on_pty(int *master, char **argv);

/* ---- Time ---- */

long now_ns(int clock);
void spin_ms(long ms);
void alarm_ms(long ms);

#endif
