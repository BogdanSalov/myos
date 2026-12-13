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

#include <lib/stdio.h>
#include <lib/stdlib.h>
#include <types.h>
#include <lib/string.h>
#include <lib/errno.h>
#include <lib/system_calls.h>
#include <lib/unistd.h>
#include <lib/fcntl.h>
#include <lib/sys/stat.h>

#define PRINT_BUF 1024

static FILE std_files[3] = {
    {0, 0, 0, 0, 0, {0}},
    {1, 0, 0, 0, 0, {0}},
    {2, 0, 0, 0, 0, {0}},
};
FILE *stdin = &std_files[0];
FILE *stdout = &std_files[1];
FILE *stderr = &std_files[2];

/* Writes everything (a pipe may take less than asked). Returns the bytes written */
static long write_all(int fd, char *buf, long n) {
    long done = 0;
    while(done < n) {
        long r = syscall(SYS_WRITE, fd, (long) (buf + done), n - done, 0, 0);
        if(r <= 0)
            break;
        done += r;
    }
    return done;
}

void printf(char *format, ...) {
    char str[PRINT_BUF];
    va_list args;
    va_start(args, format);
    int len = vsnprintf(str, PRINT_BUF, format, args);
    va_end(args);
    write_all(1, str, len);
}

int putchar(int c) {
    char ch = (char) c;
    return write_all(1, &ch, 1) == 1 ? c : EOF;
}

int puts(char *s) {
    if(fputs(s, stdout) == EOF)
        return EOF;
    return putchar('\n') == EOF ? EOF : 0;
}

int getchar() {
    return fgetc(stdin);
}

void perror(char *s) {
    char str[PRINT_BUF];
    if(s && *s)
        snprintf(str, sizeof(str), "%s: %s\n", s, strerror(errno));
    else
        snprintf(str, sizeof(str), "%s\n", strerror(errno));
    write_all(2, str, strlen(str));
}

/* Reads a line from stdin into str (256 bytes), without the newline */
static void read_line(char *str) {
    if(fgets(str, 256, stdin) == NULL) {
        str[0] = 0;
        return;
    }
    int len = strlen(str);
    if(len > 0 && str[len - 1] == '\n')
        str[len - 1] = 0;
}

void scanf(char *format, ...) {
    va_list args;
    int *d;
    char *c;
    char str[256];
    
    va_start(args, format);
    for(size_t i = 0; i < strlen(format); i++) {
        switch(format[i]) {
            case '%':
                i++;
                switch(format[i]) {
                    case 'c':
                        c = va_arg(args, char *);
                        read_line(str);
                        *c = (char) str[0];
                        break;
                    case 'd':
                    case 'i':
                        d = va_arg(args, int *);
                        read_line(str);
                        *d = atoi(str);
                        break;
                    case 's':
                        c = va_arg(args, char *);
                        read_line(str);
                        strcpy(c, str);
                        break;
                }
                break;
        }
    }
    va_end(args);
}

/* ------------------------------------------------------------------------- */
/* Files                                                                     */
/* ------------------------------------------------------------------------- */

static FILE *new_file(int fd) {
    FILE *f = (FILE *) malloc(sizeof(FILE));
    if(f == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    memset(f, 0, sizeof(FILE));
    f->fd = fd;
    return f;
}

FILE *fopen(char *path, char *mode) {
    if(path == NULL || mode == NULL) {
        errno = EINVAL;
        return NULL;
    }
    // "r" O_RDONLY, "w" O_WRONLY | O_CREAT | O_TRUNC, "a" O_WRONLY | O_CREAT | O_APPEND,
    // "+" read and write, "x" O_EXCL, "e" O_CLOEXEC, "b" nothing
    int flags;
    if(mode[0] == 'r')
        flags = O_RDONLY;
    else if(mode[0] == 'w')
        flags = O_WRONLY | O_CREAT | O_TRUNC;
    else if(mode[0] == 'a')
        flags = O_WRONLY | O_CREAT | O_APPEND;
    else {
        errno = EINVAL;
        return NULL;
    }
    for(char *m = mode + 1; *m; m++) {
        if(*m == '+')
            flags = (flags & ~O_ACCMODE) | O_RDWR;
        else if(*m == 'x')
            flags |= O_EXCL;
        else if(*m == 'e')
            flags |= O_CLOEXEC;
    }
    long fd = open(path, flags, 0666);
    if(fd < 0)
        return NULL;
    FILE *f = new_file((int) fd);
    if(f == NULL)
        syscall(SYS_CLOSE, fd, 0, 0, 0, 0);
    return f;
}

FILE *fdopen(int fd) {
    return new_file(fd);
}

int fclose(FILE *f) {
    if(f == NULL)
        return EOF;
    long r = syscall(SYS_CLOSE, f->fd, 0, 0, 0, 0);
    if(f >= std_files && f < std_files + 3)
        f->rpos = f->rlen = 0;
    else
        free(f);
    return r < 0 ? EOF : 0;
}

/**
 * Fills the read buffer. Returns the bytes in it, 0 at the end, -1 on error
 */
static int fill(FILE *f) {
    f->rpos = f->rlen = 0;
    long r = syscall(SYS_READ, f->fd, (long) f->rbuf, FILE_BUF, 0, 0);
    if(r < 0) {
        f->error = 1;
        return -1;
    }
    if(r == 0)
        f->eof = 1;
    f->rlen = (int) r;
    return (int) r;
}

/**
 * Before a write or a seek: the kernel position is after the buffered bytes,
 * move it back to where the program is
 */
static void drop_buffer(FILE *f) {
    int unread = f->rlen - f->rpos;
    if(unread > 0)
        lseek(f->fd, -unread, SEEK_CUR);
    f->rpos = f->rlen = 0;
}

size_t fread(void *buf, size_t size, size_t n, FILE *f) {
    if(f == NULL || size == 0 || n == 0)
        return 0;
    size_t want = size * n, done = 0;
    char *out = (char *) buf;
    int short_read = 0;     // a pipe or the terminal gave what it had: don't wait for more
    while(done < want) {
        if(f->rpos < f->rlen) {
            size_t k = f->rlen - f->rpos;
            if(k > want - done)
                k = want - done;
            memcpy(out + done, f->rbuf + f->rpos, k);
            f->rpos += k;
            done += k;
            continue;
        }
        if(short_read)
            break;
        long r;
        if(want - done >= FILE_BUF) {
            // Big reads go straight to the program's buffer
            r = syscall(SYS_READ, f->fd, (long) (out + done), want - done, 0, 0);
            if(r < 0) {
                f->error = 1;
                break;
            }
            if(r == 0) {
                f->eof = 1;
                break;
            }
            done += r;
            if((size_t) r < want - done + r)
                short_read = 1;
        } else {
            r = fill(f);
            if(r <= 0)
                break;
            if(r < FILE_BUF)
                short_read = 1;
        }
    }
    return done / size;
}

size_t fwrite(void *buf, size_t size, size_t n, FILE *f) {
    if(f == NULL || size == 0 || n == 0)
        return 0;
    if(f->rlen)
        drop_buffer(f);
    long r = write_all(f->fd, (char *) buf, (long) (size * n));
    if(r < (long) (size * n))
        f->error = 1;
    return (size_t) r / size;
}

int fgetc(FILE *f) {
    if(f == NULL)
        return EOF;
    if(f->rpos >= f->rlen && fill(f) <= 0)
        return EOF;
    return (unsigned char) f->rbuf[f->rpos++];
}

int fputc(int c, FILE *f) {
    unsigned char ch = (unsigned char) c;
    return fwrite(&ch, 1, 1, f) == 1 ? c : EOF;
}

/**
 * Reads a line (with its '\n') of at most n - 1 characters
 */
char *fgets(char *s, int n, FILE *f) {
    if(f == NULL || n < 2)
        return NULL;
    int i = 0;
    while(i < n - 1) {
        int c = fgetc(f);
        if(c == EOF)
            break;
        s[i++] = (char) c;
        if(c == '\n')
            break;
    }
    s[i] = 0;
    return i ? s : NULL;
}

int fputs(char *s, FILE *f) {
    size_t len = strlen(s);
    return fwrite(s, 1, len, f) == len ? 0 : EOF;
}

void fprintf(FILE *f, char *format, ...) {
    char str[PRINT_BUF];
    va_list args;
    va_start(args, format);
    vsnprintf(str, PRINT_BUF, format, args);
    va_end(args);
    fputs(str, f);
}

int fseek(FILE *f, long offset, int whence) {
    if(f == NULL) {
        errno = EBADF;
        return -1;
    }
    if(whence == SEEK_CUR)
        offset -= f->rlen - f->rpos;
    f->rpos = f->rlen = 0;
    long r = lseek(f->fd, offset, whence);
    if(r < 0)
        return -1;
    f->eof = 0;
    return 0;
}

long ftell(FILE *f) {
    if(f == NULL) {
        errno = EBADF;
        return -1;
    }
    long r = lseek(f->fd, 0, SEEK_CUR);
    return r < 0 ? -1 : r - (f->rlen - f->rpos);
}

long fsize(FILE *f) {
    if(f == NULL) {
        errno = EBADF;
        return -1;
    }
    struct stat st;
    if(fstat(f->fd, &st) < 0)
        return -1;
    return st.st_size;
}

void rewind(FILE *f) {
    fseek(f, 0, SEEK_SET);
}

int feof(FILE *f) {
    return f ? (f->eof && f->rpos >= f->rlen) : 1;
}

int ferror(FILE *f) {
    return f ? f->error : 1;
}

