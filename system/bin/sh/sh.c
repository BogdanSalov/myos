#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <termios.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <myos.h>
#include <myos_paths.h>
#include <libsys.h>
#include <keymap.h>

/*
 * sh: the MyOS shell (started by the kernel as the first program)
 *
 * A command is looked for:
 *   1. among the built-in commands: cd, pwd, start, jobs, history, help, clear,
 *      exit, halt, reboot, export, unset
 *   2. in the directories of PATH (separated by ':'), then in those of MYOS_PATH
 *      (myos_paths.h) on the current disk (/mnt/<disk>), the root disk, the
 *      hard disks and the others. "term" also finds /apps/term/term
 *   3. in the current directory, or at the given path ("dir/prog", "/mnt/fda/x/prog")
 *
 * Variables (the environment, given to the programs): export NAME=value,
 * NAME=value, unset NAME; $NAME or ${NAME} in a command is its value, $? the
 * exit code of the last command (128 + the signal if a signal ended it)
 *
 * Pipelines and redirections:
 *   a | b | c      the output of a goes to b, the output of b to c
 *   > file         stdout to a file (>> adds at the end)
 *   < file         stdin from a file
 *   2> file        stderr to a file (2>> adds at the end), 2>&1: stderr to stdout
 *   ... &          in the background
 * The programs of a pipeline form one process group: Ctrl+C stops all of them.
 *
 * Line editing: Left/Right, Home/End (Ctrl+A/Ctrl+E), Backspace, Delete, Up/Down
 * (history), Ctrl+U (clear the line), Ctrl+L (clear the screen), Ctrl+C.
 *
 * On a terminal (a console of consoled, a terminal window, the serial line) the
 * line is read in raw mode (termios) and the terminal goes back to its normal
 * mode while a command runs, with the command's process group in the foreground
 * (spawn SPAWN_FOREGROUND, tcsetpgrp); Ctrl+D on an empty line ends the shell.
 *
 * A shell started with a channel to init's service registry (startup handle 0:
 * the shells of consoled) gives every program it starts a registry channel of
 * its own (spawn_handles), so they can reach services such as seatd.
 *
 * sh -c "command" runs the command (one or more lines) and exits with its status:
 * system() and popen() of musl call it (lib/musl/build.mk). No prompt or messages
 * of its own on stdout, and the programs stay in the process group of the caller.
 */

#define LINE_LEN    256
#define PATH_LEN    256
#define MAX_JOBS    16
#define MAX_STAGES  8
#define MAX_WORDS   32
#define HISTORY     32
#define USER        "MyOS"      // in the prompt, if $USER is not set

static char line[LINE_LEN];
static int line_len = 0, line_pos = 0;
static char cwd[PATH_LEN];
static char path[PATH_LEN];
static int jobs[MAX_JOBS];
static mx_handle_t registry = MX_HANDLE_INVALID;

static char history[HISTORY][LINE_LEN];
static int hist_count = 0;      // lines stored (the last HISTORY ones are kept)

static int interactive = 1;     // 0: sh -c
static int on_tty;              // stdin is a terminal
static struct termios cooked;   // its normal mode, for the commands

/* ------------------------------------------------------------------------- */
/* Output helpers                                                            */
/* ------------------------------------------------------------------------- */

// Cursor movement (the console understands these escape sequences)
static void cursor_left(int n) {
    if(n > 0)
        printf("\x1b[%dD", n);
}

static void cursor_right(int n) {
    if(n > 0)
        printf("\x1b[%dC", n);
}

static void erase_to_end() {
    printf("\x1b[K");
}

static void clear_screen() {
    printf("\x1b[H\x1b[2J");
}

/*
 * The line is UTF-8: line_pos and line_len count bytes, the screen counts
 * characters (one column each)
 */
static int columns(int from, int to) {
    int n = 0;
    for(int i = from; i < to; i++)
        if(((unsigned char) line[i] & 0xC0) != 0x80)
            n++;
    return n;
}

static int prev_char(int pos) {
    while(pos > 0 && ((unsigned char) line[--pos] & 0xC0) == 0x80)
        ;
    return pos;
}

static int next_char(int pos) {
    while(pos < line_len && ((unsigned char) line[++pos] & 0xC0) == 0x80)
        ;
    return pos;
}

// Errors of the shell itself go to stderr
static void error(char *what, char *why) {
    fprintf(stderr, "sh: %s: %s\n", what, why);
}

static void prompt() {
    if(getcwd(cwd, sizeof(cwd)) == NULL)
        cwd[0] = 0;
    char *user = getenv("USER");
    printf("%s %s $ ", user && user[0] ? user : USER, cwd[0] ? cwd : "/");
}

/* ------------------------------------------------------------------------- */
/* Jobs                                                                      */
/* ------------------------------------------------------------------------- */

/**
 * Reports the background programs that ended. Returns how many
 */
static int check_jobs() {
    int n = 0;
    for(int i = 0; i < MAX_JOBS; i++) {
        if(jobs[i] == 0)
            continue;
        int status = 0;
        int r = waitpid(jobs[i], &status, WNOHANG);
        if(r == 0)
            continue;   // still running
        if(r > 0) {
            if(WIFSIGNALED(status))
                printf("\n[%d] %s\n", jobs[i], strsignal(WTERMSIG(status)));
            else if(WEXITSTATUS(status))
                printf("\n[%d] exited with code %d\n", jobs[i], WEXITSTATUS(status));
            else
                printf("\n[%d] done\n", jobs[i]);
        }
        jobs[i] = 0;
        n++;
    }
    return n;
}

static int add_job(int pid) {
    for(int i = 0; i < MAX_JOBS; i++) {
        if(jobs[i] == 0) {
            jobs[i] = pid;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Line editing                                                              */
/* ------------------------------------------------------------------------- */

/**
 * Replaces the line on the screen and in the buffer
 */
static void set_line(char *text) {
    cursor_left(columns(0, line_pos));
    erase_to_end();
    strncpy(line, text, LINE_LEN - 1);
    line[LINE_LEN - 1] = 0;
    line_len = line_pos = strlen(line);
    printf("%s", line);
}

// Inserts a character (a code point) at the cursor
static void insert_char(uint32_t c) {
    char u[4];
    int n = keymap_utf8(c, u);
    if(n == 0 || line_len + n > LINE_LEN - 1)
        return;
    memmove(line + line_pos + n, line + line_pos, line_len - line_pos);
    memcpy(line + line_pos, u, n);
    line_len += n;
    line[line_len] = 0;
    printf("%s", line + line_pos);
    line_pos += n;
    cursor_left(columns(line_pos, line_len));
}

/**
 * Deletes the character at pos (the one under the cursor)
 */
static void delete_at(int pos) {
    int n = next_char(pos) - pos;
    memmove(line + pos, line + pos + n, line_len - pos - n + 1);
    line_len -= n;
    printf("%s", line + pos);
    erase_to_end();
    cursor_left(columns(pos, line_len));
}

static void history_add(char *text) {
    if(text[0] == 0)
        return;
    if(hist_count > 0 && strcmp(history[(hist_count - 1) % HISTORY], text) == 0)
        return;     // the same as the last one
    strcpy(history[hist_count % HISTORY], text);
    hist_count++;
}

/**
 * Reads a line with editing and history. Returns 0 on Ctrl+C
 */
static int read_key(int timeout) {
    int c = tty_readkey(0, timeout);
    if(c < 0 && errno != EINTR && errno != EAGAIN) {
        // The terminal window closed
        tcsetattr(0, TCSANOW, &cooked);
        exit(0);
    }
    return c;
}

static int read_line_keys();

static int read_line() {
    if(on_tty)
        tty_raw(0, NULL);
    int r = read_line_keys();
    if(on_tty)
        tcsetattr(0, TCSANOW, &cooked);
    return r;
}

static int read_line_keys() {
    line_len = line_pos = 0;
    line[0] = 0;
    // Position in the history: hist_count = the new line
    int hist = hist_count;
    static char draft[LINE_LEN];    // the new line while browsing the history
    draft[0] = 0;
    while(1) {
        int c = read_key(250);
        if(c < 0) {
            msleep(50);     // not in the foreground for a moment
            continue;
        }
        if(c == 0) {
            // Nothing typed: report the background programs that ended
            if(check_jobs()) {
                prompt();
                printf("%s", line);
                cursor_left(columns(line_pos, line_len));
            }
            continue;
        }
        switch(c) {
            case 3:         // Ctrl+C
                printf("^C\n");
                return 0;
            case 4:         // Ctrl+D: the end of the input (in a terminal window)
                if(on_tty && line_len == 0) {
                    printf("exit\n");
                    tcsetattr(0, TCSANOW, &cooked);
                    exit(0);
                }
                break;
            case '\n':
                cursor_right(columns(line_pos, line_len));
                printf("\n");
                line[line_len] = 0;
                return 1;
            case '\b':
                if(line_pos > 0) {
                    cursor_left(1);
                    line_pos = prev_char(line_pos);
                    delete_at(line_pos);
                }
                break;
            case KEY_DELETE:
                if(line_pos < line_len)
                    delete_at(line_pos);
                break;
            case KEY_LEFT:
                if(line_pos > 0) {
                    cursor_left(1);
                    line_pos = prev_char(line_pos);
                }
                break;
            case KEY_RIGHT:
                if(line_pos < line_len) {
                    cursor_right(1);
                    line_pos = next_char(line_pos);
                }
                break;
            case KEY_HOME:
            case 1:         // Ctrl+A
                cursor_left(columns(0, line_pos));
                line_pos = 0;
                break;
            case KEY_END:
            case 5:         // Ctrl+E
                cursor_right(columns(line_pos, line_len));
                line_pos = line_len;
                break;
            case 21:        // Ctrl+U
                set_line("");
                break;
            case 12:        // Ctrl+L
                clear_screen();
                prompt();
                printf("%s", line);
                cursor_left(columns(line_pos, line_len));
                break;
            case KEY_UP: {
                int oldest = (hist_count > HISTORY) ? hist_count - HISTORY : 0;
                if(hist > oldest) {
                    if(hist == hist_count)
                        strcpy(draft, line);
                    hist--;
                    set_line(history[hist % HISTORY]);
                }
                break;
            }
            case KEY_DOWN:
                if(hist < hist_count) {
                    hist++;
                    set_line(hist == hist_count ? draft : history[hist % HISTORY]);
                }
                break;
            default:
                if(keymap_is_text((uint32_t) c))
                    insert_char((uint32_t) c);
                break;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Parsing                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *words[MAX_WORDS];     // program and arguments
    int nwords;
    char *in;                   // < file
    char *out;                  // > file
    int out_append;             // >>
    char *err;                  // 2> file
    int err_append;             // 2>>
    int err_to_out;             // 2>&1
} stage_t;

typedef struct {
    stage_t stages[MAX_STAGES];
    int nstages;
    int background;
} command_t;

static char words_buf[LINE_LEN * 4];
static int last_status = 0;     // $?

/**
 * $NAME, ${NAME} or $? at s: copies the value to *w (at most up to end).
 * Returns the characters of s used (0: not a variable, the $ stays)
 */
static int expand(char *s, char **w, char *end) {
    char name[64];
    int used, len = 0;
    char num[12];
    char *value;
    if(s[1] == '?') {
        snprintf(num, sizeof(num), "%d", last_status);
        value = num;
        used = 2;
    } else {
        int brace = (s[1] == '{');
        char *p = s + 1 + brace;
        while(((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_') &&
              len < (int) sizeof(name) - 1)
            name[len++] = *p++;
        name[len] = 0;
        if(len == 0 || (brace && *p != '}'))
            return 0;
        used = (int) (p - s) + brace;
        value = getenv(name);
        if(value == NULL)
            value = "";
    }
    while(*value && *w < end)
        *(*w)++ = *value++;
    return used;
}

/**
 * Splits the line into stages. Returns 0 (after printing why) if it is not valid
 */
static int parse(char *s, command_t *cmd) {
    memset(cmd, 0, sizeof(*cmd));
    char *w = words_buf;
    stage_t *st = &cmd->stages[0];
    cmd->nstages = 1;
    char **target = NULL;   // the next word is a file name for a redirection
    while(1) {
        while(*s == ' ')
            s++;
        if(*s == 0)
            break;
        if(cmd->background) {
            error("syntax error", "& must be at the end of the line");
            return 0;
        }
        // Operators
        // (at the start of a word: "2>" is a redirection, "a2>" is a word and ">")
        if(*s == '|' || *s == '<' || *s == '>' || *s == '&' || (s[0] == '2' && s[1] == '>')) {
            if(target) {
                error("syntax error", "a file name is missing");
                return 0;
            }
            if(*s == '|') {
                if(st->nwords == 0) {
                    error("syntax error", "empty command before |");
                    return 0;
                }
                if(cmd->nstages == MAX_STAGES) {
                    error("pipeline", "too many programs");
                    return 0;
                }
                st = &cmd->stages[cmd->nstages++];
                s++;
            } else if(*s == '&') {
                cmd->background = 1;
                s++;
            } else if(*s == '<') {
                target = &st->in;
                s++;
            } else if(*s == '>') {
                st->out_append = (s[1] == '>');
                target = &st->out;
                s += st->out_append ? 2 : 1;
            } else if(strncmp(s, "2>&1", 4) == 0) {
                st->err_to_out = 1;
                s += 4;
            } else {
                st->err_append = (s[2] == '>');
                target = &st->err;
                s += st->err_append ? 3 : 2;
            }
            continue;
        }
        // A word ("quoted words" can contain spaces and operators, 'single quoted'
        // ones also $ without expansion)
        char *start = w;
        char *end = words_buf + sizeof(words_buf) - 2;
        while(*s && *s != ' ' && *s != '|' && *s != '<' && *s != '>' && *s != '&') {
            if(*s == '"' || *s == '\'') {
                char q = *s++;
                while(*s && *s != q) {
                    int k = (q == '"' && *s == '$') ? expand(s, &w, end) : 0;
                    if(k)
                        s += k;
                    else if(w < end)
                        *w++ = *s++;
                    else
                        s++;
                }
                if(*s == q)
                    s++;
            } else if(*s == '$') {
                int k = expand(s, &w, end);
                if(k)
                    s += k;
                else if(w < end)
                    *w++ = *s++;
                else
                    s++;
            } else if(w < end) {
                *w++ = *s++;
            } else {
                s++;
            }
        }
        // Never run a command that was cut
        if(w >= end || (target == NULL && st->nwords == MAX_WORDS)) {
            error("syntax error", "the command is too long");
            return 0;
        }
        *w++ = 0;
        if(target) {
            *target = start;
            target = NULL;
        } else {
            st->words[st->nwords++] = start;
        }
    }
    if(target) {
        error("syntax error", "a file name is missing");
        return 0;
    }
    if(st->nwords == 0 && (cmd->nstages > 1 || st->in || st->out || st->err)) {
        error("syntax error", "a command is missing");
        return 0;
    }
    return 1;
}

/**
 * The arguments of a stage as one string for spawn (words with spaces quoted).
 * Returns 0 if they don't fit
 */
static int join_args(stage_t *st, int first, char *out, int max) {
    out[0] = 0;
    for(int i = first; i < st->nwords; i++) {
        int quote = (strchr(st->words[i], ' ') != NULL || st->words[i][0] == 0);
        if((int) (strlen(out) + strlen(st->words[i]) + 4) >= max)
            return 0;
        if(out[0])
            strcat(out, " ");
        if(quote)
            strcat(out, "\"");
        strcat(out, st->words[i]);
        if(quote)
            strcat(out, "\"");
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Programs                                                                  */
/* ------------------------------------------------------------------------- */

/**
 * Hard disks (IDE, SATA, NVMe) are searched before the floppies
 */
static int is_hard_disk(char *name) {
    return (name[0] == 'h' && name[1] == 'd') || (name[0] == 's' && name[1] == 'd') ||
           strncmp(name, "nvme", 4) == 0;
}

/**
 * The disks with programs, in search order, as the start of a path: the disk of the
 * current directory ("/mnt/<disk>"), the root (""), then the hard disks and the
 * other disks. Returns how many
 */
#define MAX_ROOTS 16
static int program_roots(char roots[][PATH_LEN]) {
    int n = 0;
    char first[32] = "";
    getcwd(cwd, sizeof(cwd));
    if(strncmp(cwd, "/mnt/", 5) == 0) {
        int len = 0;
        while(cwd[5 + len] && cwd[5 + len] != '/' && len < 31)
            len++;
        memcpy(first, cwd + 5, len);
        first[len] = 0;
        if(first[0])
            snprintf(roots[n++], PATH_LEN, "/mnt/%s", first);
    }
    roots[n++][0] = 0;
    for(int pass = 0; pass < 2; pass++) {
        DIR *d = opendir("/mnt");
        struct dirent *e;
        while(d && n < MAX_ROOTS && (e = readdir(d)) != NULL) {
            if(e->d_name[0] == '.' || is_hard_disk(e->d_name) != (pass == 0) || strcmp(e->d_name, first) == 0)
                continue;   // hard disks first
            snprintf(roots[n++], PATH_LEN, "/mnt/%s", e->d_name);
        }
        if(d)
            closedir(d);
    }
    return n;
}

static int is_file(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

/**
 * Looks for a program in the directories of PATH, then in the same places of every
 * disk; the path is left in path
 */
static int find_command(char *name) {
    if(strchr(name, '/') || name[0] == '.' || name[0] == 0)
        return 0;
    if(find_program(name, path, sizeof(path)))
        return 1;
    static char roots[MAX_ROOTS][PATH_LEN];
    int n = program_roots(roots);
    for(int i = 0; i < n; i++)
        if(find_program_in(roots[i], MYOS_PATH, name, path, sizeof(path)))
            return 1;
    return 0;
}

/**
 * Path of the program of a command into path. "start prog" is the same as "prog"
 */
static int resolve(stage_t *st, int *first_arg) {
    int i = 0;
    if(strcmp(st->words[0], "start") == 0 && st->nwords > 1)
        i = 1;
    *first_arg = i + 1;
    char *name = st->words[i];
    if(find_command(name))
        return 1;
    if(is_file(name)) {
        strncpy(path, name, sizeof(path) - 1);
        return 1;
    }
    // "/apps/term": the program of that directory
    return strchr(name, '/') && find_program(name, path, sizeof(path));
}

static void list_programs() {
    static char roots[MAX_ROOTS][PATH_LEN];
    char dir[PATH_LEN], file[PATH_LEN];
    int n = program_roots(roots);
    for(int r = 0; r < n; r++) {
        for(const char *p = MYOS_PATH; *p; p += *p == ':') {
            int len = strcspn(p, ":"), count = 0;
            snprintf(dir, sizeof(dir), "%s%.*s", roots[r], len, p);
            p += len;
            DIR *d = opendir(dir);
            struct dirent *e;
            while(d && (e = readdir(d)) != NULL) {
                if(e->d_name[0] == '.' || !find_program_in("", dir, e->d_name, file, sizeof(file)))
                    continue;
                if(count++ == 0)
                    printf("Programs in %s:\n ", dir);
                printf(" %s", e->d_name);
            }
            if(d)
                closedir(d);
            if(count)
                printf("\n");
        }
    }
}

static void help() {
    printf("Built-in commands of the shell:\n");
    printf("  cd [dir], pwd   change / show the directory (.. goes up, /mnt/fda/x is absolute)\n");
    printf("  start <prog>    start a program (the name alone is enough)\n");
    printf("  jobs, history   programs in the background, last commands\n");
    printf("  help, clear, exit (a new shell starts), halt, reboot\n");
    printf("  export NAME=value, unset NAME   variables ($NAME, $?; env lists them)\n");
    printf("Pipelines and redirections: a | b, > file, >> file, < file, 2> file, 2>&1, &\n");
    printf("Keys: Left/Right, Home/End, Up/Down (history), Ctrl+U, Ctrl+L, Ctrl+C\n");
    printf("Directories: /proc (the system as text), /dev (null, zero, tty, disks, pci, acpi),\n");
    printf("  /tmp (in memory), /mnt/<disk> (the other disks: mount, umount)\n");
    list_programs();
}

/**
 * Runs a built-in command. Returns 0 if name is not one
 */
static int builtin(stage_t *st) {
    char *name = st->words[0];
    char *arg = (st->nwords > 1) ? st->words[1] : NULL;
    if(strcmp(name, "cd") == 0) {
        if(chdir(arg ? arg : "/") != 0) {
            error(arg ? arg : "/", strerror(errno));
            last_status = 1;
        }
    } else if(strcmp(name, "pwd") == 0) {
        printf("%s\n", getcwd(cwd, sizeof(cwd)) && cwd[0] ? cwd : "/");
    } else if(strcmp(name, "jobs") == 0) {
        int any = 0;
        for(int i = 0; i < MAX_JOBS; i++)
            if(jobs[i]) {
                printf("[%d] running\n", jobs[i]);
                any = 1;
            }
        if(!any)
            printf("No programs in the background\n");
    } else if(strcmp(name, "history") == 0) {
        int oldest = (hist_count > HISTORY) ? hist_count - HISTORY : 0;
        for(int i = oldest; i < hist_count; i++)
            printf("%5d  %s\n", i + 1, history[i % HISTORY]);
    } else if(strcmp(name, "help") == 0) {
        help();
    } else if(strcmp(name, "clear") == 0) {
        clear_screen();
    } else if(strcmp(name, "exit") == 0) {
        exit(arg ? atoi(arg) : 0);
    } else if(strcmp(name, "halt") == 0 || strcmp(name, "reboot") == 0) {
        int off = strcmp(name, "halt") == 0;
        printf(off ? "Shutting down\n" : "Rebooting\n");
        // init stops the programs first (system/core/init/init.cfg); if it can't, the kernel directly
        if(getpid() != 1 && kill(1, off ? SIGUSR2 : SIGTERM) == 0) {
            for(int i = 0; i < 100; i++)
                msleep(100);
        }
        reboot(off ? RB_POWER_OFF : RB_AUTOBOOT);
    } else if(strcmp(name, "start") == 0 && st->nwords == 1) {
        printf("usage: start <program> [arguments] [&]\n");
    } else if(strcmp(name, "export") == 0 || strchr(name, '=')) {
        // export NAME=value ..., or NAME=value alone
        int first = (strcmp(name, "export") == 0) ? 1 : 0;
        if(first && st->nwords == 1) {
            for(int i = 0; environ && environ[i]; i++)
                printf("export %s\n", environ[i]);
        }
        for(int i = first; i < st->nwords; i++) {
            char *eq = strchr(st->words[i], '=');
            if(eq == NULL)
                continue;       // export NAME: every variable is exported already
            *eq = 0;
            if(setenv(st->words[i], eq + 1, 1) != 0)
                error(st->words[i], "not a valid variable name");
            *eq = '=';
        }
    } else if(strcmp(name, "unset") == 0) {
        for(int i = 1; i < st->nwords; i++)
            unsetenv(st->words[i]);
    } else {
        return 0;
    }
    return 1;
}

static int is_builtin(char *name) {
    static char *names[] = {"cd", "pwd", "jobs", "history", "help", "clear", "exit", "halt", "reboot",
                            "export", "unset", NULL};
    for(int i = 0; names[i]; i++)
        if(strcmp(name, names[i]) == 0)
            return 1;
    // NAME=value
    char *eq = strchr(name, '=');
    return eq && eq != name;
}

/**
 * Opens a redirection file on descriptor fd. Returns 0 (after printing why) on error
 */
static int redirect(char *file, int flags, int fd, int saved_err) {
    int f = open(file, flags, 0644);
    if(f < 0) {
        int e = errno;
        dup2(saved_err, 2);
        error(file, strerror(e));
        return 0;
    }
    dup2(f, fd);
    close(f);
    return 1;
}

/**
 * Sets descriptors 0, 1, 2 for stage i. prev_read: the read end of the previous
 * pipe, next_write: the write end of the next one (-1 if none)
 */
static int setup_fds(stage_t *st, int prev_read, int next_write, int saved[3]) {
    dup2(prev_read >= 0 ? prev_read : saved[0], 0);
    dup2(next_write >= 0 ? next_write : saved[1], 1);
    dup2(saved[2], 2);
    if(st->in && !redirect(st->in, O_RDONLY, 0, saved[2]))
        return 0;
    if(st->out && !redirect(st->out, O_WRONLY | O_CREAT | (st->out_append ? O_APPEND : O_TRUNC), 1, saved[2]))
        return 0;
    if(st->err && !redirect(st->err, O_WRONLY | O_CREAT | (st->err_append ? O_APPEND : O_TRUNC), 2, saved[2]))
        return 0;
    if(st->err_to_out)
        dup2(1, 2);
    return 1;
}

/**
 * Runs a command line: one program, a built-in or a pipeline
 */
/*
 * Starts one program (pgid 0: a new process group). With a registry, the
 * program gets a channel to it of its own (it stays here if the start fails)
 */
static int start(char *file, char *args, int flags, int pgid) {
    mx_handle_t reg;
    if(registry == MX_HANDLE_INVALID || mx_svc_clone(registry, &reg) != MX_OK)
        return pgid == 0 ? spawn(file, args, flags) : spawn_group(file, args, flags, pgid);
    int pid = spawn_handles(file, args, flags, pgid, &reg, 1);
    if(pid < 0) {
        int e = errno;
        mx_handle_close(reg);
        errno = e;
    }
    return pid;
}

static void execute(command_t *cmd) {
    if(cmd->nstages == 1 && cmd->stages[0].nwords == 0)
        return;
    int saved[3] = {dup(0), dup(1), dup(2)};
    if(saved[0] < 0 || saved[1] < 0 || saved[2] < 0) {
        error("redirection", strerror(errno));
        for(int i = 0; i < 3; i++)
            if(saved[i] >= 0)
                close(saved[i]);
        return;
    }

    int pids[MAX_STAGES];
    // sh -c: the programs join the shell's own group (0: a new group per pipeline)
    int n = 0, pgid = interactive ? 0 : getpid(), prev_read = -1;
    int failed = 0;     // the last stage did not start: its status
    for(int i = 0; i < cmd->nstages; i++) {
        stage_t *st = &cmd->stages[i];
        int fds[2] = {-1, -1};
        failed = 0;
        if(i < cmd->nstages - 1 && pipe(fds) != 0) {
            dup2(saved[2], 2);
            error("pipe", strerror(errno));
            failed = 1;
            break;
        }
        int ok = setup_fds(st, prev_read, fds[1], saved);
        // The shell keeps no pipe ends: only the programs have them
        if(prev_read >= 0)
            close(prev_read);
        if(fds[1] >= 0)
            close(fds[1]);
        prev_read = fds[0];
        if(!ok) {
            failed = 1;
            continue;
        }

        if(is_builtin(st->words[0])) {
            if(cmd->nstages > 1) {
                dup2(saved[2], 2);
                error(st->words[0], "a built-in command can't be in a pipeline");
                failed = 1;
                continue;
            }
            last_status = 0;
            builtin(st);
            continue;
        }
        int first;
        if(!resolve(st, &first)) {
            dup2(saved[2], 2);
            if(strcmp(st->words[0], "start") == 0 && st->nwords == 1)
                printf("usage: start <program> [arguments] [&]\n");
            else
                error(st->words[0], "command not found (help lists the commands)");
            failed = 127;
            continue;
        }
        char args[LINE_LEN];
        if(!join_args(st, first, args, sizeof(args))) {
            dup2(saved[2], 2);
            error(st->words[first - 1], strerror(E2BIG));
            failed = 126;
            continue;
        }
        int flags = cmd->background ? SPAWN_BACKGROUND : interactive ? SPAWN_FOREGROUND : 0;
        int pid = start(path, args, flags, pgid);
        if(pid < 0) {
            int e = errno;
            dup2(saved[2], 2);
            error(path, strerror(e));
            failed = 126;
            continue;
        }
        if(pgid == 0)
            pgid = pid;
        pids[n++] = pid;
    }
    if(prev_read >= 0)
        close(prev_read);
    // Back to the terminal
    for(int i = 0; i < 3; i++) {
        dup2(saved[i], i);
        close(saved[i]);
    }

    if(cmd->background) {
        last_status = failed;
        for(int i = 0; i < n; i++) {
            if(!interactive)
                continue;
            if(add_job(pids[i]))
                printf("[%d] started\n", pids[i]);
            else
                printf("[%d] started (not followed: too many jobs)\n", pids[i]);
        }
        return;
    }
    // Wait for every program of the pipeline (the status of the last one counts)
    int status = 0;
    for(int i = 0; i < n; i++)
        waitpid(pids[i], &status, 0);
    if(on_tty)
        tcsetpgrp(0, getpgrp());    // the terminal comes back to the shell
    if(failed)
        last_status = failed;
    if(n == 0 || failed)
        return;
    if(WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);
        if(sig == SIGINT) {
            if(interactive && !on_tty)     // a terminal echoes ^C itself
                printf("^C\n");
        }
        else if(sig != SIGPIPE)
            fprintf(interactive ? stdout : stderr, "%s\n", strsignal(sig));
        last_status = 128 + sig;
    } else {
        last_status = WEXITSTATUS(status);
    }
}

/**
 * sh -c: runs the lines of s (a newline in quotes belongs to a word). Returns the
 * exit code of the last command
 */
static int run_string(char *s) {
    static command_t cmd;
    while(*s) {
        char quote = 0;
        char *end = s;
        for(; *end && (quote || *end != '\n'); end++) {
            if(quote ? *end == quote : (*end == '"' || *end == '\''))
                quote = quote ? 0 : *end;
        }
        int more = (*end != 0);
        *end = 0;
        if(parse(s, &cmd))
            execute(&cmd);
        else
            last_status = 2;
        s = end + more;
    }
    return last_status;
}

int main(int argc, char **argv) {
    // The prompt and the edited line have no newline, and descriptor 1 changes
    // for redirections: every printf goes out at once
    setvbuf(stdout, NULL, _IONBF, 0);
    if(mx_svc_root(&registry) != MX_OK)
        registry = MX_HANDLE_INVALID;
    if(argc > 1 && strcmp(argv[1], "-c") == 0) {
        if(argc < 3) {
            error("-c", "a command is missing");
            return 2;
        }
        interactive = 0;
        return run_string(argv[2]);
    }
    // Ctrl+C at the prompt is a key for the shell (raw mode), not a signal
    on_tty = tcgetattr(0, &cooked) == 0;
    if(on_tty) {
        // Programs may leave the terminal in raw mode: the normal one is canonical
        cooked.c_lflag |= ICANON | ECHO | ISIG | IEXTEN;
        cooked.c_iflag |= ICRNL;
        cooked.c_oflag |= OPOST | ONLCR;
        tcsetpgrp(0, getpgrp());
    }
    printf("MyOS shell (pid %d). help lists the commands\n", getpid());
    static command_t cmd;
    while(1) {
        check_jobs();
        prompt();
        if(!read_line())
            continue;
        history_add(line);
        if(parse(line, &cmd))
            execute(&cmd);
    }
    return 0;
}
