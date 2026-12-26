#ifndef MYOS_H
#define MYOS_H

/*
 * libmyos (/system/libs/libmyos.so): the MyOS calls of the programs. musl gives the
 * standard C and POSIX ones (Linux system calls); what MyOS does its own way is here, over the MyOS system calls and handles (libsys):
 *   - spawn: start a program the MyOS way (a new process group, the terminal,
 *     startup handles), spawnvp also hands it a channel to init's service
 *     registry, which fork + exec can't (the handle table is not inherited)
 *   - keys and raw mode of a terminal (tty_raw, tty_readkey, KEY_* of keys.h)
 *   - milliseconds: ticks, msleep; fsize
 *   - the h_* handle calls of handle.h (handle.c)
 */

#include <stdio.h>
#include <stdint.h>
#include <termios.h>
#include <sys/types.h>
#include <keys.h>

#ifdef __cplusplus
extern "C" {
#endif

// Milliseconds since boot (CLOCK_MONOTONIC)
unsigned long ticks(void);
void msleep(unsigned long ms);
// The size of an open file, -1 on error
long fsize(FILE *f);

// Raw mode for reading keys (keeps NL -> CR NL on output); saved gets the old mode
int tty_raw(int fd, struct termios *saved);
// A key: a character (Unicode, from UTF-8) or a KEY_* code ('\n' Enter, '\b'
// Backspace, 3 Ctrl+C); 0 after timeout_ms (-1: wait), -1 at the end or on an error
int tty_readkey(int fd, int timeout_ms);
// The size of the terminal (TIOCGWINSZ): 0, or -1
int tty_size(int fd, int *cols, int *rows);

/*
 * The file of a program, into out: 1, or 0 if there is none. A name without '/'
 * is looked for in the directories of PATH (MYOS_PATH if it is not set), a path is
 * taken as it is. A directory stands for the program of its name inside:
 * "term" and "/apps/term" are /apps/term/term
 */
int find_program(const char *name, char *out, size_t size);
// name in the directories dirs ("/a:/b"), each inside root ("", "/mnt/sda")
int find_program_in(const char *root, const char *dirs, const char *name, char *out, size_t size);

/*
 * Starting programs (MyOS system call spawn). path: the program; args: its
 * arguments in one string ("a b \"c d\""); the child gets the environment, the
 * current directory and descriptors 0-2. Returns its pid (a child for waitpid),
 * -1 and errno on error
 */
// The child leads a new process group, unless SPAWN_GROUP
#define SPAWN_BACKGROUND    1   // no keyboard
#define SPAWN_FOREGROUND    2   // its group gets the terminal (if the caller has it)
#define SPAWN_GROUP         4   // spawn_group: joins the process group pgid
#define SPAWN_HANDLES       8   // spawn_handles: handles go to the child
int spawn(char *path, char *args, int flags);
int spawn_group(char *path, char *args, int flags, int pgid);
// Moves the handles to the child (its startup handles); on error they stay here
int spawn_handles(char *path, char *args, int flags, int pgid, const int32_t *handles, int count);
/*
 * spawn with execvp's arguments: file without '/' is looked for in PATH, argv[1...]
 * become its arguments (EINVAL if one has a '"'); flags SPAWN_BACKGROUND or
 * SPAWN_FOREGROUND. If this program has a channel to init's service registry
 * (startup handle 0), the child gets one of its own, so it can reach services
 * (netd, seatd...) like the programs the shell starts
 */
pid_t spawnvp(const char *file, char *const argv[], int flags);

#ifdef __cplusplus
}
#endif

#endif
