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

#ifndef UNISTD_H
#define UNISTD_H

#include <types.h>
#include "sysinfo.h"
#include "errno.h"

pid_t fork();       // child's pid in the parent, 0 in the child, -1 on error
void exit(int code);
pid_t getpid();
pid_t gettid();                     // the id of the calling thread (= getpid in a one-thread program)
pid_t getppid();                    // the parent's pid (0: started by the kernel)
int arch_prctl(int code, unsigned long addr);  // ARCH_SET_FS / ARCH_GET_FS (lib/syscall_nr.h)
struct timespec;
// Futex operations (kernel/include/shared/futex.h): >= 0, or -1 with errno
long futex(int *uaddr, int op, int val, const struct timespec *timeout, int *uaddr2, int val3);
/*
 * Thread-local storage (lib/libc/crt/crt0.c): a new thread needs a block of
 * __tls_size() bytes; __tls_init(block) copies the TLS image into it and returns
 * the thread pointer to give to arch_prctl(ARCH_SET_FS) (or to clone)
 */
unsigned long __tls_size();
void *__tls_init(void *block);

/*
 * File descriptors. Every program starts with 0 (stdin), 1 (stdout) and 2 (stderr):
 * the terminal, or what the shell redirected them to. Functions return -1 on
 * error and set errno
 */
#define STDIN_FILENO    0
#define STDOUT_FILENO   1
#define STDERR_FILENO   2

// open, openat, creat: fcntl.h (O_RDONLY, O_CREAT...); stat, fstat, mkdir: sys/stat.h
int close(int fd);
long read(int fd, void *buf, long n);       // 0 at the end of the data
long write(int fd, void *buf, long n);
long pread(int fd, void *buf, long n, long off);           // at off; the position stays
long pwrite(int fd, const void *buf, long n, long off);
int getuid();                       // 0: there are no users (getgid, geteuid, getegid too)
int geteuid();
int getgid();
int getegid();
int pipe2(int fds[2], int flags);   // O_CLOEXEC, O_NONBLOCK
int dup3(int fd, int newfd, int flags);     // O_CLOEXEC
// Random bytes of the kernel CRNG; waits until it is seeded unless GRND_NONBLOCK
// (EAGAIN) or GRND_INSECURE. getentropy: at most 256 bytes, all or -1
#define GRND_NONBLOCK   1
#define GRND_RANDOM     2
#define GRND_INSECURE   4
long getrandom(void *buf, unsigned long len, unsigned int flags);
int getentropy(void *buf, unsigned long len);
long lseek(int fd, long offset, int whence);    // SEEK_SET, SEEK_CUR, SEEK_END; after the end is allowed
int dup(int fd);                            // a copy of fd on the lowest free descriptor
int dup2(int fd, int newfd);                // newfd becomes a copy of fd
int pipe(int fds[2]);                       // fds[0] reads what is written to fds[1]
int isatty(int fd);                         // 1 if fd is a terminal (ioctl TIOCGWINSZ works)
// Device control (fb.h: FBIOGET_INFO...): -1 and ENOTTY if fd is not such a device
int ioctl(int fd, unsigned long request, void *arg);
// Memory mappings: sys/mman.h (mmap, munmap, mprotect, msync, shm_open, memfd_create)
int ftruncate(int fd, long size);           // new size of a file open for writing
// Sessions and process groups (terminals: termios.h)
int setsid();                               // new session, no terminal (EPERM for a group leader)
int setpgid(int pid, int pgid);             // pid 0: the caller; pgid 0: its own pid
int getpgid(int pid);
int getpgrp();
int getsid(int pid);
// fcntl.h: fcntl (FD_CLOEXEC, O_NONBLOCK); poll.h: poll; sys/socket.h: local sockets

#ifndef SEEK_SET
#define SEEK_SET    0
#define SEEK_CUR    1
#define SEEK_END    2
#endif

// Files and directories (lib/libc/fs.c). Listing a directory: dirent.h (opendir, readdir)
int chdir(char *path);
int fchdir(int fd);                         // an open directory (O_DIRECTORY)
char *getcwd(char *buf, size_t size);
int unlink(const char *path);               // a file (EISDIR for a directory)
int unlinkat(int dirfd, const char *path, int flags);   // AT_REMOVEDIR: like rmdir
int rmdir(const char *path);                // an empty directory
int truncate(const char *path, long length);
int fsync(int fd);
int fdatasync(int fd);
// access: does path exist (F_OK), can it be read / written / run (R_OK, W_OK, X_OK)
#ifndef F_OK
#define F_OK    0
#define X_OK    1
#define W_OK    2
#define R_OK    4
#endif
int access(const char *path, int mode);
int faccessat(int dirfd, const char *path, int mode, int flags);

// Time
typedef struct {
    int year;
    int month;
    int day;
    int hour;
    int minute;
    int second;
} time_info_t;

void msleep(unsigned long ms);
int usleep(unsigned long us);           // microseconds (time.h: nanosleep, clock_gettime)
void sleep(unsigned long seconds);
unsigned long ticks();      // milliseconds since boot
int gettime(time_info_t *t);

// Memory: moves the end of the heap (malloc uses it)
void *sbrk(long increment);

// System information (see sysinfo.h), read from /proc (lib/libproctext/proctext.c)
int sysinfo(sysinfo_t *info);
int proclist(procinfo_t *list, int max);    // returns the number of processes
int memmap(memregion_t *list, int max);     // memory map from the firmware

// Filesystems: mount("sdb", "/mnt/sdb", "fat") (source: a disk name or /dev/<disk>;
// fstype "fat", "tmpfs", or NULL to find it), umount("/mnt/sdb")
int mount(char *source, char *target, char *fstype);
int umount(char *target);
// Signals (signal.h): kill(pid, SIGTERM); pid < 0: the process group -pid
int kill(int pid, int sig);

// Programs
#define SPAWN_BACKGROUND    1   // no keyboard
#define SPAWN_FOREGROUND    2   // gets the keyboard (if the caller has it)
#define SPAWN_GROUP         4   // spawn_group: joins a process group
#define SPAWN_HANDLES       8   // spawn_handles: handles go to the child
#define WNOHANG             1   // waitpid: don't wait

// waitpid status (the Linux encoding)
#define WEXITSTATUS(s)      (((s) >> 8) & 0xFF)     // exit(code): code & 0xFF
#define WTERMSIG(s)         ((s) & 0x7F)            // the signal that ended it
#define WIFEXITED(s)        (WTERMSIG(s) == 0)
#define WIFSIGNALED(s)      (WTERMSIG(s) != 0 && WTERMSIG(s) != 0x7F)

/*
 * Starts a program (path relative to the current directory) with its arguments
 * in one string ("a b \"c d\"") and the environment (environ). Returns its pid,
 * -1 on error
 */
int spawn(char *path, char *args, int flags);
/*
 * Like spawn, in the process group pgid (the pid of the first program of a
 * pipeline): Ctrl+C stops the whole group, which shares the keyboard.
 * The child gets the caller's descriptors 0, 1 and 2: redirect them with dup2
 * before spawn (and put them back after) to send its output to a file or a pipe
 */
int spawn_group(char *path, char *args, int flags, int pgid);
/*
 * spawn (pgid 0) or spawn_group (pgid > 0) that also moves handles (int32_t
 * values, kernel/include/shared/handle.h) to the child: it finds them as its startup
 * handles (mx_startup_handle in libsys), like a program started with
 * h_process_spawn. On error they stay with the caller. The child is still a
 * child for waitpid; the caller gets no handle to it
 */
int spawn_handles(char *path, char *args, int flags, int pgid, const int32_t *handles, int count);
/*
 * Replaces the program of this process with the executable path (relative to the
 * current directory). The pid, the open descriptors, the current directory, the
 * process group, the blocked signals and the alarm stay; caught signals go back
 * to SIG_DFL (ignored ones stay ignored). argv and envp end with NULL (argv NULL:
 * argv[0] is the path; envp NULL: an empty environment). At most 64 arguments,
 * 8 KB of them, and the environment like spawn. Returns only on error: -1, errno
 * (ENOENT, EACCES: not a file, ENOEXEC: not an executable, E2BIG, EFAULT, ENOMEM).
 * execv: with environ; execvp: a name without '/' is looked for in PATH;
 * execl: the arguments in the call, ending with NULL
 */
int execve(char *path, char **argv, char **envp);
int execv(char *path, char **argv);
int execvp(char *file, char **argv);
int execl(char *path, char *arg, ...);
/*
 * Waits for a child to end (pid -1: any child) and removes it. status: WIFEXITED
 * and WEXITSTATUS(status) is the exit code, or WIFSIGNALED if a signal ended it
 * (Ctrl+C, kill, an error), WTERMSIG(status) is the signal. Returns its pid, 0 with
 * WNOHANG if no child ended yet, -1 if there is no such child
 */
int waitpid(int pid, int *status, int options);

// Key codes of the keys without a character (tty_readkey, gui messages, keymap.h;
// Ctrl+letter gives 1..26). Above the last Unicode code point (0x10FFFF), so every
// character (tty_readkey decodes UTF-8) is told apart from them
#define KEY_UP      0x110000
#define KEY_DOWN    0x110001
#define KEY_LEFT    0x110002
#define KEY_RIGHT   0x110003
#define KEY_HOME    0x110004
#define KEY_END     0x110005
#define KEY_DELETE  0x110006
#define KEY_PGUP    0x110007
#define KEY_PGDN    0x110008

void poweroff();
void reboot();

// System values (Linux numbers). The CPU counts come from /proc/timer:
// CONF = CPUs the firmware lists, ONLN = CPUs MyOS started. -1 + EINVAL if unknown
#define _SC_PAGESIZE            30
#define _SC_PAGE_SIZE           _SC_PAGESIZE
#define _SC_NPROCESSORS_CONF    83
#define _SC_NPROCESSORS_ONLN    84
long sysconf(int name);

#endif
